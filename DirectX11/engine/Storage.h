#pragma once

#include "../CommandList.h"
#include <map>

struct IniSection;

namespace ModEngine {

struct Program;
enum class Lifetime { Invalid, Pass, Draw, Frame, Camera, History, Persistent };
enum class AccessMode { Read, Write, Previous };

struct Access {
	CustomResource *resource;
	AccessMode mode;
};

struct Storage {
	struct Version {
		CustomResource value;
		unsigned frame = 0;
	};
	Lifetime lifetime = Lifetime::Invalid;
	std::map<unsigned, Version> versions;
	std::atomic_flag busy;
};

bool DefineStorage(CustomResource &resource, std::wstring_view lifetime);
bool CompileAccess(Program &program, const IniSection &section);
bool Allows(const CustomResource &resource, bool read);
bool Ready(const CustomResource &resource, CommandListState *state);
bool ParseNames(const std::wstring &value, std::vector<std::wstring> &names);

class ResourceScope {
	struct Binding {
		Storage *storage;
		Storage::Version *version;
		bool write;
		bool owns;
	};
	CommandListState *state;
	ResourceScope *parent;
	std::vector<Binding> bindings;

public:
	explicit ResourceScope(CommandListState *state) : state(state), parent(state->resource_scope) {}
	~ResourceScope();
	bool Enter(Program &program);
	CustomResource *Resolve(Storage &storage) const;
	bool Finish(bool success);
};

}
