#pragma once

#include "TextureDHash.h"
#include "../DHashRect.h"

#include <memory>
#include <unordered_set>
#include <vector>

#include "BufferHash.h"
#include "../mesh/Runtime.h"
#include "CmdState.h"
#include "RayTrace.h"
#include "SkinMeshTracker.h"
#include "TextureHash.h"

struct Dx12DeferredWrites;
class Dx12Device;
class Dx12DescriptorSpan;

inline Mesh::Input Dx12SkinInput(const Mesh::Producer &producer, const SkinTexcoord &uv,
	const SkinObservation::Fingerprint &fetch)
{
	Mesh::Input input{};
	input.format = {Mesh::Backend::Dx12, {0, 1, 2}, 1, fetch.uv_format, {producer.stride, 0, uv.stride}, producer.shader};
	input.range = {uv.index.first, uv.index.count, 0};
	input.width = uv.index.width;
	input.views = {{producer.position, {fetch.versions[0], uv.hash, uv.data_hash, uv.bytes}, producer.blend,
		{fetch.versions[1], uv.index.hash, uv.index.data_hash, uv.index_bytes}}};
	return input;
}

struct Dx12Transition {
	ID3D12Resource *resource;
	UINT subresource;
	LONG state;
};

struct Dx12IndirectSignature {
	static const GUID key;
	D3D12_INDIRECT_ARGUMENT_TYPE action;
	UINT stride, arguments;
	UINT64 constants, descriptors;
	bool writes_uav, changes_root;
};

// Wraps every kind of list that is recorded through ID3D12GraphicsCommandList:
// direct, bundle, compute and copy. Video lists are left to the game.
class Dx12GraphicsCommandList final : public ID3D12GraphicsCommandList10
{
public:
	static const GUID ProxyIID;
	static void *sVtbl;

	ID3D12GraphicsCommandList10 *mOrig;
	Dx12Device *mDevice;
	// Highest N of the ID3D12GraphicsCommandListN the original implements
	int mVersion;
	bool mBundle;
	bool mCopyList;
	bool mInRenderPass = false;
	struct GameTargetOrder {
		bool enabled = false;
		UINT depth_slot = UINT_MAX;
	} mGameTargetOrder;
	volatile LONG mRef;

	// Since the last Reset. A list is recorded by one thread at a time.
	UINT mDraws;
	uint64_t mRecordedDraws = 0;
	uint64_t mBundleDraws = 0;
	UINT mDispatches;
	// For a bundle, what its dispatches can write, see Dx12BundleDispatched
	std::vector<ID3D12Resource*> mBundleWrites;
	bool mBundleWritesUnknown = false;
	// See Dx12FlushFastDraws
	UINT mFastDraws;
	// Counts the times the list was reset, to tell one recording of it
	// from the next
	UINT mResets;
	UINT mCapturePass = 0;

	Dx12CmdState mState;
	Dx12RayRecording mRays;
	std::vector<SkinObservation> mSkinObservations;
	LodBatch mLod;
	struct MeshProof {
		Mesh::Ticket ticket;
		UINT64 *predicate = nullptr;
		uint32_t hash = 0;
		struct Source {
			UINT64 address, serial, version;
			bool operator==(const Source &) const = default;
		};
		std::array<Source, 4> sources;
		uint32_t source_mask = 15;
		const UINT64 *prerequisite = nullptr;
		bool visible(ID3D12CommandQueue *queue) const;
	};
	std::array<MeshProof, 16> mMeshProofs;
	std::array<uint16_t, 16> mBufferProofMasks{};
	UINT mMeshCount = 0;
	std::weak_ptr<const Mesh::Program> mSkinProgram;
	std::weak_ptr<struct LodProgram> mLodProgram;
	uintptr_t mLodDevice = 0;
	struct SkinCheck {
		size_t observation;
		Dx12Ray::Range source;
		UINT hash;
		std::optional<Dx12RayRecording::CacheDispatch> cache;

		void Resolve(SkinObservation &write, ID3D12CommandQueue *queue) const;
	};
	std::vector<SkinCheck> mSkinChecks;
	ID3D12Resource *mSkinPredicates = nullptr;
	UINT64 *mSkinPredicateData = nullptr;
	UINT mSkinPredicateCount = 0;

	// What mods had this list use, see Dx12ShimPin. Kept until the list is
	// reset: a closed list may be executed more than once.
	std::vector<IUnknown*> mPins;
	// Some of those by what they hash to, so that what every draw of a mod
	// uses is not pinned once for each of them. Emptied along with mPins.
	IUnknown *mPinned[32];
	Dx12DescriptorSpan *mLastDescriptorSpan = nullptr;
	// Pinned backing resources that may have been implicitly promoted for reads.
	std::unordered_set<ID3D12Resource*> mShimReads;
	// Both native resources are pinned by the copy until Reset. Only a
	// non-null source denotes a snapshot still valid in this recording.
	struct DepthCopy {
		ID3D12Resource *source, *destination;
		UINT64 serial, version;

		void Invalidate(ID3D12Resource *resource)
		{
			if (source == resource)
				source = nullptr;
		}
	} mDepthCopy{};
	void CheckDepthWrite();
	// Whether the list has been executed since it was last reset
	bool mExecuted;
	// The value of the shim's fence that says what the mods had done for
	// this list has been executed, see Dx12ShimQueueWaits
	UINT64 mShimFence;
	std::unique_ptr<Dx12DeferredWrites> mDeferredWrites;
	void DiscardWrites();
	// The queue the list was last executed on, which is taken for the one
	// it will be executed on again. Not referenced, only compared.
	ID3D12CommandQueue *mQueue;

	// Whether the engine has anything to do for draws with mPipeline,
	// see Dx12DrawWanted
	ID3D12PipelineState *mWantedPipeline;
	UINT mWantedGeneration;
	bool mWanted;

	// What the registry has on the pipeline state and root signatures
	// last asked about, see Dx12ListPipeline. Forgotten at Reset, as the
	// game only keeps those alive for a list that is being recorded.
	ID3D12PipelineState *mInfoPipeline;
	const Dx12PipelineInfo *mInfo;
	ID3D12RootSignature *mInfoSignature[2];
	const Dx12RootSignatureInfo *mSignatureInfo[2];
	// The same for the pipeline states asked about before: a renderer goes
	// back and forth between those of its materials from one draw to the
	// next, and the registry is behind a lock that all lists share.
	// wanted is what Dx12DrawWanted came to as of wanted_generation.
	// A game's list goes through more pipeline states than a handful of
	// entries hold without two of them sharing one, and each time they
	// do the lock is back. An entry of an older epoch than the list's is
	// read as empty, which forgets them all without clearing them:
	static const unsigned PIPELINE_MEMO_BITS = 7;
	struct PipelineMemo {
		ID3D12PipelineState *pipeline;
		const Dx12PipelineInfo *info;
		UINT wanted_generation;
		UINT epoch;
		bool wanted;
	} mPipelineMemo[1 << PIPELINE_MEMO_BITS];
	UINT mMemoEpoch;

	PipelineMemo* MemoOf(ID3D12PipelineState *pipeline)
	{
		PipelineMemo *memo = &mPipelineMemo[((UINT64)(uintptr_t)pipeline * 0x9e3779b97f4a7c15ull) >> (64 - PIPELINE_MEMO_BITS)];

		if (memo->epoch != mMemoEpoch) {
			memo->pipeline = NULL;
			memo->info = NULL;
			memo->wanted_generation = 0;
			memo->wanted = false;
			memo->epoch = mMemoEpoch;
		}
		return memo;
	}

	// The resource states this list leaves behind, in recording order.
	// They only become true when the list is executed, which is when the
	// queue hands them to the resource tracker, each time it is.
	std::vector<Dx12Transition> mTransitions;
	size_t mAfterAliasing = 0;
	// Only explicit transitions are cached. Current output bindings can
	// change without adding a barrier.
	struct TextureStates {
		ID3D12Resource *resource;
		size_t scanned;
		UINT epoch;
		UINT recorded;
		LONG states[2];
	} mTextureStates[D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
	const TextureStates &TextureTransitions(ID3D12Resource *resource, UINT planes, bool placed);
	// The same for what the copies it records write to buffers
	Dx12ListBufferWrites mBufferWrites;
	// Uploads to textures whose hash is worked out when the list is first
	// executed, see Dx12TextureUpload
	std::vector<Dx12TextureUpload> mTextureUploads;
	std::vector<Dx12DHashRequest> mDHashRequests;
	std::shared_ptr<struct Dx12CaptureFence> mCaptureFence;
	std::vector<Dx12DHashBarrier> mDHashBarriers;
	void DHashAliasingBarrier(const D3D12_RESOURCE_ALIASING_BARRIER *alias);
	struct TextureWrite {
		enum class Kind { Copy, Discard, Clear };
		ID3D12Resource *resource;
		UINT mip;
		DHashRect dst;
		ID3D12Resource *copy_source = nullptr;
		UINT src_mip = 0;
		DHashRect src{};
		Kind kind = Kind::Copy;
	};
	void RecordTextureOutput(ID3D12Resource *resource, UINT mip, bool cleared);
	void RecordUavClear(D3D12_CPU_DESCRIPTOR_HANDLE handle, ID3D12Resource *resource, UINT count);
	void RecordTextureWrite(const TextureWrite &write);
	std::vector<TextureWrite> mDHashWrites;

	Dx12GraphicsCommandList(Dx12Device *device, ID3D12GraphicsCommandList *orig);

	bool Usable(REFIID riid);
	void Abandon();
	void ForgetInfo();

#include "generated/Dx12GraphicsCommandList.decl.inl"
};
