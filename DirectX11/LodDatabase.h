#pragma once

#include "LodDiscovery.h"
#include <string>

namespace LodMapping {
struct Signature {
	uint64_t vs, ps;
	unsigned instances, first_instance;
	std::vector<uint32_t> layout;
	Parts source, target;
	bool vulkan;
	std::vector<std::pair<unsigned, unsigned>> bones;
	auto operator<=>(const Signature &) const = default;
};

struct Hint {
	uint32_t hash;
	unsigned first, count;
	auto operator<=>(const Hint &) const = default;
};

using Definitions = std::map<std::wstring, Hint>;

class Database {
	std::set<Signature> verified, candidates;
	std::set<std::pair<Hint, Hint>> active, disabled;
	uint64_t build = 0;
	bool dirty = false;

public:
	void open(const Definitions &definitions);
	void close();
	void scan();
	void update();
	void clear();
	bool known(const Signature &key) const;
	bool suggested(const Hint &from, const Hint &to) const;
	void observe(const Signature &key, bool confirmed);
	void invalidate(const Signature &key);
};
}
