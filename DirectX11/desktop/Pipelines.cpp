#include "../dx12/PipelineStateJson.h"
#include "Pipelines.h"
#include "Analysis.h"
#include "../dx12/CmdState.h"
#include "../../ShaderFingerprint/Features.h"
#include "../../ShaderFingerprint/Fnv.h"

#include <bit>
#include <format>
#include <fstream>
#include <map>

namespace DesktopAnalysis {
using nlohmann::json;

namespace {
json fixed_state(const Dx12PipelineInfo &pipeline)
{
	json state = json::array();
	auto add = [&](D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type, const auto &value) {
		state.push_back({type, value});
	};
	const auto &bytes = pipeline.creation;
	if (pipeline.creation_stream) {
		for (size_t pos = 0; pos < bytes.size();) {
			const auto *part = bytes.data() + pos;
			auto type = *reinterpret_cast<const D3D12_PIPELINE_STATE_SUBOBJECT_TYPE*>(part);
			auto size = subobject_size(type);
			if (!size || size > bytes.size() - pos)
				return nullptr;
			visit_pipeline_state(type, [&]<class T>() {
				add(type, *stream_value<T>(part));
				return sizeof(StreamSubobject<T>);
			});
			if (type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT) {
				const auto *output = stream_value<D3D12_STREAM_OUTPUT_DESC>(part);
				if (output->NumEntries || output->NumStrides)
					return nullptr;
			}
			if (type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING &&
				stream_value<D3D12_VIEW_INSTANCING_DESC>(part)->ViewInstanceCount)
				return nullptr;
			pos += size;
		}
	} else if (pipeline.shaders[DX12_STAGE_CS]) {
		const auto &d = *reinterpret_cast<const D3D12_COMPUTE_PIPELINE_STATE_DESC*>(bytes.data());
		add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK, d.NodeMask);
		add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS, d.Flags);
	} else {
		const auto &d = *reinterpret_cast<const D3D12_GRAPHICS_PIPELINE_STATE_DESC*>(bytes.data());
		if (d.StreamOutput.NumEntries || d.StreamOutput.NumStrides)
			return nullptr;
		add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND, d.BlendState);
		add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, d.SampleMask);
		add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER, d.RasterizerState);
		add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL, d.DepthStencilState);
		add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE, d.IBStripCutValue);
		add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, d.PrimitiveTopologyType);
		D3D12_RT_FORMAT_ARRAY colors{};
		colors.NumRenderTargets = d.NumRenderTargets;
		std::copy_n(d.RTVFormats, d.NumRenderTargets, colors.RTFormats);
		add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, colors);
		add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, d.DSVFormat);
		add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, d.SampleDesc);
		add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK, d.NodeMask);
		add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS, d.Flags);
	}
	return state;
}
}

struct PipelineBatch::Data {
	struct Blob {
		UINT offset, bytes;
	};
	std::map<UINT64, Blob> blobs;
	std::vector<BYTE> bytes;
	std::map<UINT64, UINT> ids;
	json pipelines = json::array();
	json draws = json::array();
	bool stopped = false;

	bool Store(UINT64 hash, std::span<const BYTE> source)
	{
		auto [it, inserted] = blobs.try_emplace(hash, UINT(bytes.size()), UINT(source.size()));
		if (!inserted) {
			if (it->second.bytes == source.size() &&
				!memcmp(bytes.data() + it->second.offset, source.data(), source.size()))
				return true;
			Missing("conflicting D3D12 pipeline blob");
			return false;
		}
		if (!Reserve(source.size())) {
			blobs.erase(it);
			return false;
		}
		bytes.insert(bytes.end(), source.begin(), source.end());
		return true;
	}
};

PipelineBatch::PipelineBatch() : data(std::make_unique<Data>()) {}
PipelineBatch::~PipelineBatch() = default;

void PipelineBatch::Record(uint32_t frame, uint32_t draw, const Dx12CmdState &state,
	const Dx12PipelineInfo &pipeline, const Dx12RootSignatureInfo *signature)
{
	if (data->stopped)
		return;
	if (data->draws.size() >= 50000 || !pipeline.serial || pipeline.creation.empty() ||
		!pipeline.shaders_known || !signature || signature->blob.empty()) {
		Missing("D3D12 pipeline, root signature or draw capacity unavailable");
		data->stopped = true;
		return;
	}

	auto [it, added] = data->ids.try_emplace(pipeline.serial, UINT(data->pipelines.size()));
	if (added) {
		auto fixed = fixed_state(pipeline);
		if (fixed.is_null() || data->pipelines.size() >= 4096) {
			Missing("unsupported D3D12 pipeline state or pipeline count exceeded");
			data->stopped = true;
			return;
		}
		const auto &root = signature->blob;
		auto root_hash = fnv_64_buf(root.data(), root.size());
		if (!data->Store(root_hash, root)) {
			data->stopped = true;
			return;
		}
		json stages = json::object();
		for (const auto &source : pipeline.sources) {
			if (!source)
				continue;
			if (!source->bytecode || !source->size) {
				Missing("D3D12 original shader unavailable");
				data->stopped = true;
				return;
			}
			if (!data->Store(source->hash, {source->bytecode, source->size})) {
				data->stopped = true;
				return;
			}
			stages[dx12_stage_names[source->stage]] = std::format("{:016x}", source->hash);
		}
		json layout = json::array();
		for (const auto &e : pipeline.input_layout)
			layout.push_back({e.semantic, e.index, e.format, e.slot, e.offset, e.per_instance, e.step_rate});
		data->pipelines.push_back({{"root", std::format("{:016x}", root_hash)}, {"shaders", std::move(stages)},
			{"layout", std::move(layout)}, {"state", std::move(fixed)}});
	}

	json row = {{"frame", frame}, {"draw", draw}, {"pipeline", it->second}};
	const bool compute = pipeline.shaders[DX12_STAGE_CS] != nullptr;
	if (!compute) {
		row["topology"] = state.topology;
		row["index"] = state.index_buffer.Format;
		for (auto slots = pipeline.vb_slots; slots; slots &= slots - 1) {
			UINT slot = std::countr_zero(slots);
			const auto &view = state.vertex_buffers[slot];
			if (view.BufferLocation)
				row["strides"].push_back({slot, view.StrideInBytes});
		}
	}
	const auto &args = compute ? state.compute : state.graphics;
	for (UINT i = 0; i < signature->parameters.size(); ++i) {
		const auto &param = signature->parameters[i];
		if (param.type != D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS)
			continue;
		for (UINT j = 0; j < param.constant_count; ++j) {
			const UINT offset = param.constant_offset + j;
			if (args.constants_set & (1ull << offset))
				row["constants"].push_back({i, j, args.constants[offset]});
		}
	}
	data->draws.push_back(std::move(row));
}

bool PipelineBatch::Write(const std::wstring &path)
{
	std::ofstream binary((path + L"\\pipelines.bin").c_str(), std::ios::binary);
	if (!data->bytes.empty())
		binary.write(reinterpret_cast<const char*>(data->bytes.data()), data->bytes.size());
	binary.close();
	if (!binary)
		return false;

	json blobs = json::object();
	for (const auto &[hash, blob] : data->blobs)
		blobs[std::format("{:016x}", hash)] = {{"offset", blob.offset}, {"bytes", blob.bytes}};
	json shaders = json::object();
	for (const auto &pipeline : data->pipelines) {
		for (const auto &[stage, id] : pipeline.at("shaders").items()) {
			const auto &hash = id.get_ref<const std::string&>();
			if (shaders.contains(hash))
				continue;
			const auto &blob = blobs.at(hash);
			auto features = ShaderFingerprint::AnalyzeD3D({data->bytes.data() + blob.at("offset").get<UINT>(),
				blob.at("bytes").get<UINT>()});
			if (!features)
				continue;
			json resources = json::array();
			for (const auto &r : features->resources)
				resources.push_back({{"kind", r.kind}, {"space", r.space}, {"slot", r.slot}, {"bytes", r.bytes},
					{"dimension", r.dimension}, {"sampler_mode", r.sampler_mode}});
			shaders[hash] = {{"stage", stage}, {"format", features->format == ShaderFingerprint::Format::DXIL ? "DXIL" : "DXBC"},
				{"resources_known", features->resources_known}, {"resources", std::move(resources)}};
		}
	}
	json manifest;
	manifest["version"] = 1;
	manifest["blobs"] = std::move(blobs);
	manifest["shaders"] = std::move(shaders);
	manifest["pipelines"] = std::move(data->pipelines);
	manifest["draws"] = std::move(data->draws);
	std::ofstream file((path + L"\\pipelines.json").c_str(), std::ios::binary);
	file << manifest;
	file.close();
	return file.good();
}
}
