#include <cstdint>
#include "Common/Data/Format/IniFile.h"
#include "Common/Net/URL.h"
#include "Common/Log.h"
#include "Common/StringUtils.h"

#include "Core/ConfigSettings.h"
#include "Core/ConfigValues.h"
#include "Core/Config.h"

bool ConfigSetting::ReadFromIniSection(ConfigBlock *configBlock, const Section *section, bool applyDefaultIfMissing) const {
	char *owner = (char *)configBlock;
	_dbg_assert_msg_(offset_ >= 0 && offset_ < configBlock->Size(), "offset: %d size: %d", (int)offset_, (int)configBlock->Size());

	switch (type_) {
	case Type::TYPE_BOOL:
	{
		bool *target = (bool *)(owner + offset_);
		if (!section || !section->Get(iniKey_, target)) {
			if (applyDefaultIfMissing) {
				*target = defaultCallback_.b ? defaultCallback_.b() : default_.b;
			}
			return false;
		}
		return true;
	}
	case Type::TYPE_INT:
	{
		int *target = (int *)(owner + offset_);
		if (translateFrom_ && section) {
			std::string value;
			if (section->Get(iniKey_, &value)) {
				*((int *)(owner + offset_)) = translateFrom_(value);
				return true;
			}
		}
		if (!section || !section->Get(iniKey_, target)) {
			if (applyDefaultIfMissing) {
				*target = defaultCallback_.i ? defaultCallback_.i() : default_.i;
			}
			return false;
		}
		return true;
	}
	case Type::TYPE_UINT32:
	{
		uint32_t *target = (uint32_t *)(owner + offset_);
		if (!section || !section->Get(iniKey_, target)) {
			if (applyDefaultIfMissing) {
				*target = defaultCallback_.u ? defaultCallback_.u() : default_.u;
			}
			return false;
		}
		return true;
	}
	case Type::TYPE_UINT64:
	{
		uint64_t *target = (uint64_t *)(owner + offset_);
		if (!section || !section->Get(iniKey_, target)) {
			if (applyDefaultIfMissing) {
				*target = defaultCallback_.lu ? defaultCallback_.lu() : default_.lu;
			}
			return false;
		}
		return true;
	}
	case Type::TYPE_FLOAT:
	{
		float *target = (float *)(owner + offset_);
		if (!section || !section->Get(iniKey_, target)) {
			if (applyDefaultIfMissing) {
				*target = defaultCallback_.f ? defaultCallback_.f() : default_.f;
			}
			return false;
		}
		return true;
	}
	case Type::TYPE_STRING:
	{
		std::string *target = (std::string *)(owner + offset_);
		if (!section || !section->Get(iniKey_, target)) {
			if (applyDefaultIfMissing) {
				if (defaultCallback_.s) {
					*target = defaultCallback_.s();
				} else if (default_.s) {
					*target = default_.s;
				} else {
					target->clear();
				}
			}
			return false;
		}
		return true;
	}
	case Type::TYPE_STRING_VECTOR:
	{
		// No support for callbacks for these yet. that's not an issue.
		std::vector<std::string> *ptr = (std::vector<std::string> *)(owner + offset_);
		if (!section || !section->Get(iniKey_, ptr)) {
			if (applyDefaultIfMissing && default_.v) {
				CopyStrings(ptr, *default_.v);
			}
			return false;
		}
		MakeUnique(*ptr);
		return true;
	}
	case Type::TYPE_PATH:
	{
		Path *target = (Path *)(owner + offset_);
		std::string tmp;
		if (!section || !section->Get(iniKey_, &tmp)) {
			if (applyDefaultIfMissing) {
				if (defaultCallback_.p) {
					*target = defaultCallback_.p();
				} else {
					*target = Path(default_.p);
				}
			}
			return false;
		}
		*target = Path(tmp);
		return true;
	}
	default:
		_dbg_assert_msg_(false, "Get%.*s): Unexpected ini setting type: %d", STR_VIEW(iniKey_), (int)type_);
		return false;
	}
}

