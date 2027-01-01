#pragma once

namespace Replay {
struct OriginalRoot {
	ComPtr<ID3D12RootSignature> object;
	ComPtr<ID3D12VersionedRootSignatureDeserializer> layout;
	const D3D12_ROOT_SIGNATURE_DESC1 *desc = nullptr;
};

class OriginalPipelines {
	std::vector<BYTE> binary;
	std::map<std::string, D3D12_SHADER_BYTECODE> blobs;
	std::map<std::string, OriginalRoot> roots;
	ComPtr<ID3D12Device2> device2;
	std::map<UINT, State> states;
	const json *pipelines = nullptr;

	OriginalRoot &root(const std::string &hash)
	{
		auto [it, added] = roots.try_emplace(hash);
		auto &result = it->second;
		if (added) {
			const auto &data = blobs.at(hash);
			CHECK(device->CreateRootSignature(0, data.pShaderBytecode, data.BytecodeLength, IID_PPV_ARGS(&result.object)));
			CHECK(D3D12CreateVersionedRootSignatureDeserializer(data.pShaderBytecode, data.BytecodeLength,
				IID_PPV_ARGS(&result.layout)));
			const D3D12_VERSIONED_ROOT_SIGNATURE_DESC *version;
			CHECK(result.layout->GetRootSignatureDescAtVersion(D3D_ROOT_SIGNATURE_VERSION_1_1, &version));
			result.desc = &version->Desc_1_1;
			if (result.desc->Flags & (D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
				D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED))
				throw std::runtime_error("directly indexed descriptor heaps are not captured");
		}
		return result;
	}

	void create(State &state, const json &source, const OriginalRoot &signature)
	{
		state.root = signature.object;
		std::vector<BYTE> stream;
		append_stream_subobject(&stream, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, state.root.Get());
		static const std::map<std::string, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE> stages{
			{"vs", D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS}, {"ps", D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS},
			{"ds", D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS}, {"hs", D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS},
			{"gs", D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS}, {"cs", D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS}};
		for (auto &[name, hash] : source.at("shaders").items())
			append_stream_subobject(&stream, stages.at(name), blobs.at(hash.get<std::string>()));

		std::vector<D3D12_INPUT_ELEMENT_DESC> inputs;
		const auto &layout = source.at("layout");
		if (!layout.is_array() || layout.size() > D3D12_IA_VERTEX_INPUT_STRUCTURE_ELEMENT_COUNT)
			throw std::runtime_error("invalid captured input layout");
		for (const auto &element : layout) {
			const auto &semantic = element.at(0).get_ref<const std::string&>();
			if (semantic.empty() || semantic.size() > 255 || semantic.contains('\0'))
				throw std::runtime_error("invalid captured input semantic");
			inputs.push_back({semantic.c_str(), number(element.at(1)), DXGI_FORMAT(number(element.at(2), 191)),
				number(element.at(3), 31), number(element.at(4)), element.at(5).get<bool>() ?
					D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA : D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
				number(element.at(6))});
		}
		if (!inputs.empty())
			append_stream_subobject(&stream, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT,
				D3D12_INPUT_LAYOUT_DESC{inputs.data(), UINT(inputs.size())});

		std::bitset<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MAX_VALID> seen;
		for (const auto &part : source.at("state")) {
			auto type = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE(number(part.at(0), UINT(seen.size() - 1)));
			if (seen.test(type) || !visit_pipeline_state(type, [&]<class T>() {
				auto value = part.at(1).get<T>();
				if constexpr (std::is_same_v<T, D3D12_RT_FORMAT_ARRAY>) {
					if (value.NumRenderTargets > D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT)
						throw std::runtime_error("invalid D3D12 target count");
				}
				append_stream_subobject(&stream, type, value);
				return sizeof(StreamSubobject<T>);
			}))
				throw std::runtime_error("unsupported or repeated pipeline state subobject");
			seen.set(type);
		}
		D3D12_PIPELINE_STATE_STREAM_DESC desc{stream.size(), stream.data()};
		HRESULT result = device2->CreatePipelineState(&desc, IID_PPV_ARGS(&state.pso));
		if (FAILED(result))
			throw std::runtime_error(std::format("CreatePipelineState failed ({:08x}) for {}", UINT(result),
				source.at("shaders").dump()));
	}

public:
	void load(const char *path, const json &scene)
	{
		pipelines = &scene.at("pipelines");
		if (!pipelines->is_array() || pipelines->empty() || pipelines->size() > 4096)
			throw std::runtime_error("invalid D3D12 pipeline count");
		CHECK(device->QueryInterface(IID_PPV_ARGS(&device2)));
		std::ifstream file(std::string(path) + ".pso", std::ios::binary | std::ios::ate);
		if (!file || file.tellg() <= 0 || file.tellg() > (512 << 20))
			throw std::runtime_error("missing or oversized original pipeline data");
		binary.resize(size_t(file.tellg()));
		file.seekg(0);
		if (!file.read(reinterpret_cast<char*>(binary.data()), binary.size()))
			throw std::runtime_error("incomplete original pipeline data");
		std::map<UINT, std::string> offsets;
		for (const auto &[key, desc] : scene.at("blobs").items()) {
			const UINT offset = number(desc.at("offset"), UINT(binary.size()));
			const UINT size = number(desc.at("bytes"), UINT(binary.size()) - offset);
			if (size < 32 || !offsets.emplace(offset, key).second)
				throw std::runtime_error("invalid original pipeline blob");
			blobs.emplace(key, D3D12_SHADER_BYTECODE{binary.data() + offset, size});
		}
		size_t next = 0;
		for (const auto &[offset, key] : offsets) {
			const auto &blob = blobs.at(key);
			if (offset != next || memcmp(blob.pShaderBytecode, "DXBC", 4) ||
				std::format("{:016x}", fnv_64_buf(blob.pShaderBytecode, blob.BytecodeLength)) != key)
				throw std::runtime_error("invalid original pipeline blob " + key);
			next += blob.BytecodeLength;
		}
		if (next != binary.size())
			throw std::runtime_error("unreferenced original pipeline bytes");
	}

	const D3D12_ROOT_SIGNATURE_DESC1 &bind(Command &cmd, const json &row)
	{
		UINT index = number(row.at("pipeline"));
		const auto &source = pipelines->at(index);
		const auto &stages = source.at("shaders");
		if (stages.contains("cs") != cmd.compute || stages.size() != row.at("shaders").size())
			throw std::runtime_error("wrong pipeline stages for call");
		for (const auto &[stage, id] : row.at("shaders").items())
			if (!stages.contains(stage))
				throw std::runtime_error("missing original " + stage);
		const auto &signature = root(source.at("root").get_ref<const std::string&>());
		auto [it, added] = states.try_emplace(index);
		if (added)
			create(it->second, source, signature);
		cmd.state = &it->second;
		if (!cmd.compute)
			cmd.topology = D3D12_PRIMITIVE_TOPOLOGY(number(row.at("topology"), D3D_PRIMITIVE_TOPOLOGY_32_CONTROL_POINT_PATCHLIST));
		return *signature.desc;
	}

private:
	struct Binding {
		D3D12_DESCRIPTOR_RANGE_TYPE type = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
		UINT view = UINT_MAX;
		Slot slot{};
		auto operator<=>(const Binding &) const = default;
	};
	std::map<std::vector<Binding>, D3D12_GPU_DESCRIPTOR_HANDLE> tables;
	ComPtr<ID3D12DescriptorHeap> samplers;
	UINT sampler_count = 0;

	D3D12_GPU_DESCRIPTOR_HANDLE table(std::vector<Binding> bindings, const json &views,
		const std::vector<Resource> &resources, UINT64 constants, UINT &cursor)
	{
		if (bindings.empty())
			throw std::runtime_error("empty descriptor table");
		auto [it, added] = tables.try_emplace(std::move(bindings));
		if (!added)
			return it->second;
		const auto &entries = it->first;
		const bool sampler = entries.front().type == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
		if (sampler && !samplers) {
			D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER,
				D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
			CHECK(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&samplers)));
		}
		auto *heap = sampler ? samplers.Get() : gpu_heap;
		const UINT size = sampler ? device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER) : view_size;
		const UINT limit = sampler ? D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE : GPU_HEAP_DESCRIPTORS;
		auto &position = sampler ? sampler_count : cursor;
		if (entries.size() > limit - position)
			throw std::runtime_error(sampler ? "sampler heap exhausted" : "descriptor heap exhausted");
		it->second.ptr = heap->GetGPUDescriptorHandleForHeapStart().ptr + UINT64(position) * size;
		const auto base = heap->GetCPUDescriptorHandleForHeapStart();
		for (const auto &entry : entries) {
			D3D12_CPU_DESCRIPTOR_HANDLE dest{base.ptr + SIZE_T(position++) * size};
			if (sampler) {
				D3D12_SAMPLER_DESC desc{};
				desc.Filter = entry.view == 2 ? D3D12_FILTER_COMPARISON_MIN_MAG_MIP_POINT : D3D12_FILTER_MIN_MAG_MIP_POINT;
				desc.AddressU = desc.AddressV = desc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
				desc.ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
				desc.MaxLOD = D3D12_FLOAT32_MAX;
				desc.MaxAnisotropy = 1;
				device->CreateSampler(&desc, dest);
			} else if (entry.type == D3D12_DESCRIPTOR_RANGE_TYPE_CBV) {
				D3D12_CONSTANT_BUFFER_VIEW_DESC fallback{constants, 65536};
				device->CreateConstantBufferView(entry.view == UINT_MAX ? &fallback : &resources.at(entry.view).cbv, dest);
			} else if (entry.view == UINT_MAX) {
				const bool uav = entry.type == D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
				descriptor(nullptr, {uav ? Slot::Output : Slot::Pixel, 0, 0, DXGI_FORMAT_R8G8B8A8_UNORM,
					D3D12_SRV_DIMENSION_TEXTURE2D}, json::object(), dest);
			} else {
				const auto &view = views.at(entry.view);
				const auto &id = view.at("resource");
				auto *object = id.is_null() ? nullptr : resources.at(number(id)).object.Get();
				descriptor(object, entry.slot, view, dest);
			}
		}
		return it->second;
	}

public:
	ID3D12DescriptorHeap *sampler_heap() const { return samplers.Get(); }

	void arguments(Command &cmd, const json &row, const Pipeline &p, const json &views,
		const std::vector<UINT> &indices, const std::vector<Resource> &resources, const std::map<UINT, Shader> &shaders,
		UINT64 constants, UINT &cursor)
	{
		const auto &layout = bind(cmd, row);
		constexpr D3D12_SHADER_VISIBILITY visibility[] = {D3D12_SHADER_VISIBILITY_VERTEX, D3D12_SHADER_VISIBILITY_PIXEL,
			D3D12_SHADER_VISIBILITY_DOMAIN, D3D12_SHADER_VISIBILITY_ALL, D3D12_SHADER_VISIBILITY_ALL,
			D3D12_SHADER_VISIBILITY_HULL, D3D12_SHADER_VISIBILITY_GEOMETRY};
		const UINT stages[] = {p.vs, p.ps, p.ds, p.cs, 0, p.hs, p.gs};
		std::vector<std::tuple<UINT, UINT, UINT>> cbvs;
		if (row.contains("cbvs")) {
			constexpr std::string_view names[] = {"vs", "ps", "ds", "cs", "", "hs", "gs"};
			for (const auto &binding : row.at("cbvs")) {
				auto stage = std::ranges::find(names, binding.at(0).get_ref<const std::string&>());
				UINT reg = number(binding.at(1), 13);
				UINT id = number(binding.at(2));
				if (stage == std::end(names) || !stages[stage - names] || !resources.at(id).cbv.BufferLocation)
					throw std::runtime_error("invalid captured CBV binding");
				cbvs.emplace_back(UINT(stage - names), reg, id);
			}
		}
		for (UINT i = 0; i < layout.NumParameters; ++i) {
			const auto &param = layout.pParameters[i];
			auto visible = [&](size_t stage) {
				return param.ShaderVisibility == D3D12_SHADER_VISIBILITY_ALL || param.ShaderVisibility == visibility[stage];
			};
			auto find = [&](D3D12_DESCRIPTOR_RANGE_TYPE type, UINT space, UINT reg) {
				Binding b{type};
				if (space)
					return b;
				if (type == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER) {
					for (size_t stage = 0; stage < std::size(stages); ++stage) {
						auto shader = shaders.find(stages[stage]);
						if (shader != shaders.end() && visible(stage))
							for (auto [slot, mode] : shader->second.samplers)
								if (slot == reg)
									b.view = mode;
					}
				} else if (type == D3D12_DESCRIPTOR_RANGE_TYPE_CBV) {
					for (auto [stage, slot, id] : cbvs) {
						if (reg != slot || !visible(stage))
							continue;
						if (b.view != UINT_MAX && b.view != id)
							throw std::runtime_error("conflicting constant buffers in a shared root parameter");
						b.view = id;
					}
				} else {
					for (size_t j = 0; j < indices.size(); ++j) {
						const auto &slot = p.slots[j];
						const bool output = slot.stage == Slot::Output;
						if (slot.reg != reg || output != (type == D3D12_DESCRIPTOR_RANGE_TYPE_UAV) ||
							!visible(output && !p.compute ? Slot::Pixel : slot.stage))
							continue;
						if (b.view != UINT_MAX && !views.at(b.view).at("resource").is_null()) {
							if (!views.at(indices[j]).at("resource").is_null() &&
								views.at(b.view).at("resource") != views.at(indices[j]).at("resource"))
								throw std::runtime_error("conflicting views in a shared root parameter");
							continue;
						}
						b.view = indices[j];
						b.slot = slot;
					}
				}
				return b;
			};

			if (param.ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
				const auto &desc = param.DescriptorTable;
				std::vector<Binding> entries;
				UINT pos = 0;
				for (UINT j = 0; j < desc.NumDescriptorRanges; ++j) {
					const auto &range = desc.pDescriptorRanges[j];
					if (range.OffsetInDescriptorsFromTableStart != D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND)
						pos = range.OffsetInDescriptorsFromTableStart;
					if (pos > 4096 || range.NumDescriptors > 4096 - pos)
						throw std::runtime_error("unbounded or oversized D3D12 descriptor range");
					const bool sampler = range.RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
					if (entries.size() < pos + range.NumDescriptors)
						entries.resize(pos + range.NumDescriptors, sampler ? Binding{range.RangeType} : Binding{});
					for (UINT n = 0; n < range.NumDescriptors; ++n)
						entries[pos++] = find(range.RangeType, range.RegisterSpace, range.BaseShaderRegister + n);
				}
				auto handle = table(std::move(entries), views, resources, constants, cursor);
				cmd.arguments.push_back({param.ParameterType, i, handle.ptr});
			} else if (param.ParameterType == D3D12_ROOT_PARAMETER_TYPE_CBV) {
				auto b = find(D3D12_DESCRIPTOR_RANGE_TYPE_CBV, param.Descriptor.RegisterSpace, param.Descriptor.ShaderRegister);
				cmd.arguments.push_back({param.ParameterType, i,
					b.view == UINT_MAX ? constants : resources.at(b.view).cbv.BufferLocation});
			} else if (param.ParameterType != D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
				const bool uav = param.ParameterType == D3D12_ROOT_PARAMETER_TYPE_UAV;
				auto b = find(uav ? D3D12_DESCRIPTOR_RANGE_TYPE_UAV : D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
					param.Descriptor.RegisterSpace, param.Descriptor.ShaderRegister);
				if (b.view == UINT_MAX)
					continue;
				const auto &view = views.at(b.view);
				if (view.at("resource").is_null() || !b.slot.stride)
					throw std::runtime_error("unavailable D3D12 root buffer");
				const auto &r = resources.at(number(view.at("resource")));
				cmd.arguments.push_back({param.ParameterType, i, r.object->GetGPUVirtualAddress() + number(view.at("offset"))});
			}
		}
		if (row.contains("constants")) {
			if (row.at("constants").size() > D3D12_MAX_ROOT_COST)
				throw std::runtime_error("too many D3D12 root constants");
			for (const auto &v : row.at("constants")) {
				const UINT i = number(v.at(0)), offset = number(v.at(1));
				if (i >= layout.NumParameters || layout.pParameters[i].ParameterType != D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS ||
					offset >= layout.pParameters[i].Constants.Num32BitValues)
					throw std::runtime_error("invalid D3D12 root constant");
				cmd.arguments.push_back({D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, i, number(v.at(2)), offset});
			}
		}
	}

	void finish()
	{
		tables.clear();
		roots.clear();
		blobs.clear();
		std::vector<BYTE>().swap(binary);
		pipelines = nullptr;
	}

	size_t count() const { return states.size(); }
};
}
