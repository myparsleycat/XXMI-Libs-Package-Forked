#include "HlslSignature.h"
#include "../../ThirdPartyLibs/DXC/dxcisense.h"

#include <algorithm>
#include <charconv>
#include <span>

using Microsoft::WRL::ComPtr;

template <class T> struct DxcArray {
	T **items = nullptr;
	unsigned size = 0;

	DxcArray() = default;
	DxcArray(const DxcArray &) = delete;
	DxcArray &operator=(const DxcArray &) = delete;

	~DxcArray()
	{
		for (unsigned i = 0; i < size; ++i)
			items[i]->Release();
		CoTaskMemFree(items);
	}
};

static ComPtr<IDxcCursor> find_cursor(IDxcCursor *parent, DxcCursorKind kind, const char *name = nullptr)
{
	DxcArray<IDxcCursor> children;
	if (FAILED(parent->GetChildren(0, UINT_MAX, &children.size, &children.items)))
		return {};
	for (unsigned i = 0; i < children.size; ++i) {
		IDxcCursor *cursor = children.items[i];
		DxcCursorKind child_kind;
		if (FAILED(cursor->GetKind(&child_kind)) || child_kind != kind)
			continue;
		if (!name)
			return cursor;
		char *spelling = nullptr;
		BOOL definition = FALSE;
		cursor->GetSpelling(&spelling);
		cursor->IsDefinition(&definition);
		const bool matches = spelling && !strcmp(spelling, name) && definition;
		CoTaskMemFree(spelling);
		if (matches)
			return cursor;
	}
	return {};
}

struct HlslToken {
	std::string_view text;
	unsigned start;
};

static bool tokenize(IDxcTranslationUnit *unit, IDxcSourceRange *signature, std::string_view source, std::vector<HlslToken> &tokens)
{
	DxcArray<IDxcToken> parsed_tokens;
	if (FAILED(unit->Tokenize(signature, &parsed_tokens.items, &parsed_tokens.size)))
		return false;
	tokens.reserve(parsed_tokens.size);
	for (unsigned i = 0; i < parsed_tokens.size; ++i) {
		IDxcToken *token = parsed_tokens.items[i];
		DxcTokenKind kind;
		ComPtr<IDxcSourceRange> range;
		unsigned start, end;
		if (FAILED(token->GetKind(&kind)) || FAILED(token->GetExtent(&range))
		    || FAILED(range->GetOffsets(&start, &end)) || end > source.size() || start > end)
			return false;
		if (kind != DxcTokenKind_Comment)
			tokens.push_back({ source.substr(start, end - start), start });
	}
	return true;
}

bool FitHlslInputs(DxcCreateInstanceProc create, std::string *source, const std::string &profile,
		const std::vector<HlslInputFit> &fits, std::string *why)
{
	ComPtr<IDxcIntelliSense> parser;
	if (FAILED(create(CLSID_DxcIntelliSense, IID_PPV_ARGS(&parser)))) {
		*why = "the DXC HLSL parser is not available";
		return false;
	}
	*why = "the DXC HLSL parser could not identify the parameters and body of main";
	ComPtr<IDxcIndex> index;
	ComPtr<IDxcUnsavedFile> file;
	ComPtr<IDxcTranslationUnit> unit;
	const char *arguments[] = { "-T", profile.c_str(), "-HV", "2016" };
	const char *filename = "shader.hlsl";
	if (FAILED(parser->CreateIndex(&index)) ||
	    FAILED(parser->CreateUnsavedFile(filename, source->data(), (unsigned)source->size(), &file)) ||
	    FAILED(index->ParseTranslationUnit(filename, arguments, ARRAYSIZE(arguments),
			file.GetAddressOf(), 1, DxcTranslationUnitFlags_None, &unit)))
		return false;

	unsigned diagnostic_count = 0;
	if (FAILED(unit->GetNumDiagnostics(&diagnostic_count)))
		return false;
	for (unsigned i = 0; i < diagnostic_count; ++i) {
		ComPtr<IDxcDiagnostic> diagnostic;
		DxcDiagnosticSeverity severity;
		if (FAILED(unit->GetDiagnostic(i, &diagnostic)) || FAILED(diagnostic->GetSeverity(&severity)))
			return false;
		if (severity >= DxcDiagnostic_Error) {
			char *text = nullptr;
			if (SUCCEEDED(diagnostic->FormatDiagnostic(
				    (DxcDiagnosticDisplayOptions)(DxcDiagnostic_DisplaySourceLocation | DxcDiagnostic_DisplayColumn), &text)) && text)
				*why = std::string("the DXC HLSL parser reported: ") + text;
			CoTaskMemFree(text);
			return false;
		}
	}

	ComPtr<IDxcCursor> root;
	if (FAILED(unit->GetCursor(&root)))
		return false;
	auto entry = find_cursor(root.Get(), DxcCursor_FunctionDecl, "main");
	if (!entry)
		return false;
	auto body = find_cursor(entry.Get(), DxcCursor_CompoundStmt);
	if (!body)
		return false;

	ComPtr<IDxcSourceLocation> name, brace;
	ComPtr<IDxcSourceRange> signature, body_range;
	unsigned body_start, body_end;
	int parameter_count;
	if (FAILED(entry->GetLocation(&name)) || FAILED(entry->GetNumArguments(&parameter_count)) || parameter_count <= 0 ||
	    FAILED(body->GetExtent(&body_range)) || FAILED(body_range->GetOffsets(&body_start, &body_end)) ||
	    FAILED(body_range->GetStart(&brace)) || FAILED(parser->GetRange(name.Get(), brace.Get(), &signature)))
		return false;

	std::vector<HlslToken> tokens;
	if (!tokenize(unit.Get(), signature.Get(), *source, tokens))
		return false;
	if (tokens.size() < 3 || tokens[0].text != "main" || tokens[1].text != "(")
		return false;
	if (body_start >= source->size() || (*source)[body_start] != '{')
		return false;

	const auto parameter_tokens = std::span(tokens).subspan(2);
	const auto at_offset = [&](unsigned offset) {
		return std::ranges::lower_bound(parameter_tokens, offset, {}, &HlslToken::start);
	};
	std::vector<UINT> matched(fits.size());
	std::string prefix = "xxmi_fit_";
	while (source->find(prefix) != std::string::npos)
		prefix += '_';
	std::string parameters, locals, records;
	auto find_fit = [&](std::string_view spelling, unsigned &index) {
		const size_t letters = spelling.find_last_not_of("0123456789") + 1;
		index = 0;
		if (letters < spelling.size() &&
		    std::from_chars(spelling.data() + letters, spelling.data() + spelling.size(), index).ec != std::errc{})
			return fits.end();
		return std::ranges::find_if(fits, [&](const HlslInputFit &fit) {
			return index - fit.index < fit.rows && fit.name.size() == letters &&
				!_strnicmp(spelling.data(), fit.name.c_str(), letters);
		});
	};
	auto append = [&](const std::string &declaration) {
		if (!declaration.empty()) {
			if (!parameters.empty())
				parameters += ", ";
			parameters += declaration;
		}
	};
	auto emit = [&](IDxcCursor *parameter, std::span<const HlslToken> decl, unsigned end, const std::string &field) {
		std::string declaration = source->substr(decl.front().start, end - decl.front().start);
		const auto spelling = decl.back().text;
		unsigned index = 0;
		const auto it = decl.size() >= 4 && decl[decl.size() - 2].text == ":" ? find_fit(spelling, index) : fits.end();
		if (field.empty() && (it == fits.end() || std::ranges::any_of(decl, [](const HlslToken &t) {
			    return t.text == "out" || t.text == "inout";
		    }))) {
			append(declaration);
			return true;
		}
		ComPtr<IDxcSourceLocation> location;
		unsigned name_offset;
		if (FAILED(parameter->GetLocation(&location)) ||
		    FAILED(location->GetSpellingLocation(nullptr, nullptr, nullptr, &name_offset)))
			return false;
		auto argument = std::ranges::lower_bound(decl, name_offset, {}, &HlslToken::start);
		if (argument == decl.end() || argument->start != name_offset || argument == decl.begin())
			return false;
		const std::string variable = field.empty() ? std::string(argument->text) : field;
		if (!field.empty())
			declaration.replace(name_offset - decl.front().start, argument->text.size(), variable);
		if (it == fits.end()) {
			append(declaration);
			return true;
		}
		const auto qualifiers = decl.first(decl.size() - 2);
		const size_t fit_index = it - fits.begin();
		const auto &fit = *it;
		const UINT row = index - fit.index;
		if (row != matched[fit_index]++)
			return false;
		if (!fit.centroid_semantic.empty() &&
		    (fit.same_register || std::ranges::any_of(qualifiers, [](const HlslToken &t) { return t.text == "centroid"; }))) {
			declaration.replace(declaration.size() - (end - decl.back().start), spelling.size(), fit.centroid_semantic);
			append(declaration);
			return true;
		}
		const HlslToken &type = *std::prev(argument);
		const std::string original_type(type.text);
		std::string base = original_type;
		unsigned components = 1;
		if (!base.empty() && base.back() >= '1' && base.back() <= '4') {
			components = base.back() - '0';
			base.pop_back();
		}
		if (fit.boolean && original_type != "uint")
			return false;
		if (!fit.boolean && fit.rows == 1 && fit.components >= components) {
			append(declaration);
			return true;
		}
		// Only a scalar or vector declared by its plain name can be rebuilt from its components
		const bool identifier = (isalpha((unsigned char)original_type[0]) || original_type[0] == '_') &&
			std::ranges::all_of(original_type, [](char c) { return isalnum((unsigned char)c) || c == '_'; });
		const bool matrix = base.size() > 1 && base.back() == 'x' && isdigit((unsigned char)base[base.size() - 2]);
		const auto after_argument = std::next(argument);
		const bool array = after_argument != decl.end() && after_argument->text == "[";
		if (!identifier || matrix || array) {
			*why = "an input it reads has a type that cannot be cut down: " + original_type + (array ? "[]" : "");
			return false;
		}

		locals += "\n  " + original_type + " " + variable + " = ";
		if (!fit.components) {
			declaration.clear();
			locals += "0;";
		} else {
			if (fit.rows > 1 && (base != "float" || components < fit.components ||
			    std::ranges::any_of(qualifiers, [&](const HlslToken &t) {
				    return t.start < type.start && t.text != "in" && t.text != "linear";
			    })))
				return false;
			std::string replacement = prefix + std::to_string(fit_index);
			if (!row) {
				declaration = source->substr(decl.front().start, type.start - decl.front().start);
				if (fit.boolean)
					declaration += "bool " + replacement;
				else
					declaration += base + (fit.components > 1 ? std::to_string(fit.components) : "") + " " + replacement;
				if (fit.rows > 1)
					declaration += "[" + std::to_string(fit.rows) + "]";
				const auto after_name = argument->start + argument->text.size();
				declaration.append(*source, after_name, end - after_name);
			} else {
				declaration.clear();
			}
			if (fit.rows > 1)
				replacement += "[" + std::to_string(row) + "]";
			if (fit.boolean) {
				// D3D exposes a front-facing primitive as all bits set in an integer input.
				locals += replacement + " ? 0xffffffffu : 0u;";
				append(declaration);
				return true;
			}
			locals += original_type + "(" + replacement;
			for (unsigned k = fit.components; k < components; ++k)
				locals += ", 0";
			locals += ");";
		}
		append(declaration);
		return true;
	};
	size_t first = 2;
	unsigned parameters_end = 0;
	for (int i = 0; i < parameter_count; ++i) {
		ComPtr<IDxcCursor> parameter;
		ComPtr<IDxcSourceRange> range;
		unsigned start, end;
		if (FAILED(entry->GetArgumentAt(i, &parameter)) || FAILED(parameter->GetExtent(&range))
		    || FAILED(range->GetOffsets(&start, &end)))
			return false;
		auto suffix = at_offset(end);
		if (suffix != parameter_tokens.end() && suffix->text == ":") {
			++suffix;
			if (suffix == parameter_tokens.end())
				return false;
			++suffix;
		}
		const size_t separator = (size_t)(suffix - parameter_tokens.begin()) + 2;
		const bool last = i + 1 == parameter_count;
		if (first >= separator || suffix == parameter_tokens.end() || suffix->text != (last ? ")" : ","))
			return false;
		parameters_end = suffix->start;

		const bool explicit_in = tokens[first].text == "in";
		const size_t type = first + explicit_in;
		ComPtr<IDxcCursor> record;
		if (separator == type + 2)
			record = find_cursor(root.Get(), DxcCursor_StructDecl, std::string(tokens[type].text).c_str());
		std::vector<HlslToken> members;
		if (record) {
			ComPtr<IDxcSourceRange> extent;
			if (FAILED(record->GetExtent(&extent)) || !tokenize(unit.Get(), extent.Get(), *source, members))
				return false;
			unsigned index;
			bool affected = false;
			for (size_t j = 1; j < members.size() && !affected; ++j)
				affected = members[j - 1].text == ":" && find_fit(members[j].text, index) != fits.end();
			if (!affected)
				record.Reset();
		}
		if (!record) {
			if (!emit(parameter.Get(), std::span(tokens).subspan(first, separator - first), parameters_end, {}))
				return false;
		} else {
			// Flatten only the entry point. Helpers and the shader body still see the original structure.
			DxcArray<IDxcCursor> fields;
			ComPtr<IDxcSourceRange> extent;
			if (FAILED(record->GetChildren(0, UINT_MAX, &fields.size, &fields.items)) || !fields.size)
				return false;
			records += "\n  " + source->substr(tokens[type].start, parameters_end - tokens[type].start) + " = { ";
			for (unsigned j = 0; j < fields.size; ++j) {
				auto *field = fields.items[j];
				DxcCursorKind kind;
				if (FAILED(field->GetKind(&kind)) || kind != DxcCursor_FieldDecl ||
				    FAILED(field->GetExtent(&extent)) || FAILED(extent->GetOffsets(&start, &end)))
					return false;
				auto begin = std::ranges::lower_bound(members, start, {}, &HlslToken::start);
				auto stop = std::ranges::lower_bound(members, end, {}, &HlslToken::start);
				if (begin >= stop || members.end() - stop < 3 || stop->text != ":" || stop[2].text != ";")
					return false;
				const auto value = prefix + std::to_string(i) + "_" + std::to_string(j);
				if (!emit(field, std::span(begin, stop + 2), stop[2].start, value))
					return false;
				if (j)
					records += ", ";
				records += value;
			}
			records += " };";
		}
		first = separator + 1;
	}
	if (!std::ranges::equal(matched, fits, {}, {}, &HlslInputFit::rows)) {
		*why = "a semantic the compiled shader reads was not found among the parameters of main";
		return false;
	}
	source->insert(body_start + 1, locals + records);
	const unsigned begin = tokens[1].start + 1;
	source->replace(begin, parameters_end - begin, parameters);
	why->clear();
	return true;
}

ComPtr<IDxcResult> CompileWithBooleanFrontFace(DxcCreateInstanceProc create, IDxcCompiler3 *compiler,
		const DxcBuffer &buffer, std::vector<const wchar_t*> args, IDxcIncludeHandler *includes)
{
	ComPtr<IDxcResult> result;
	ComPtr<IDxcBlobUtf8> text;
	HRESULT status;
	args.push_back(L"-P");
	if (FAILED(compiler->Compile(&buffer, args.data(), (UINT32)args.size(), includes, IID_PPV_ARGS(&result)))
	    || !result || FAILED(result->GetStatus(&status)) || FAILED(status)
	    || FAILED(result->GetOutput(DXC_OUT_HLSL, IID_PPV_ARGS(&text), nullptr)) || !text)
		return {};
	std::string source(text->GetStringPointer(), text->GetStringLength()), why;
	if (!FitHlslInputs(create, &source, "ps_6_0", {{"SV_IsFrontFace", 0, 1, true}}, &why))
		return {};
	args.pop_back();
	DxcBuffer patched = { source.data(), source.size(), DXC_CP_UTF8 };
	if (FAILED(compiler->Compile(&patched, args.data(), (UINT32)args.size(), nullptr, IID_PPV_ARGS(&result)))
	    || !result || FAILED(result->GetStatus(&status)) || FAILED(status))
		return {};
	return result;
}
