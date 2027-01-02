#pragma once

#include <windows.h>
#include <dxcapi.h>
#include <wrl/client.h>

#include <string>
#include <vector>

struct HlslInputFit {
	std::string name;
	UINT index;
	UINT components;
	bool boolean = false;
	std::string centroid_semantic;
	UINT rows = 1;
	bool same_register = false;
};

bool FitHlslInputs(DxcCreateInstanceProc create, std::string *source, const std::string &profile,
		const std::vector<HlslInputFit> &fits, std::string *why);

Microsoft::WRL::ComPtr<IDxcResult> CompileWithBooleanFrontFace(DxcCreateInstanceProc create, IDxcCompiler3 *compiler,
		const DxcBuffer &buffer, std::vector<const wchar_t*> args, IDxcIncludeHandler *includes);
