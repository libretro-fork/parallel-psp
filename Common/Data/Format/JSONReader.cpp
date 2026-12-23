#include <new>

#include <formats/rjson.h>
#include <string/rstrtod.h>

#include "Common/Data/Format/JSONReader.h"
#include "Common/StringUtils.h"
#include "Common/File/VFS/VFS.h"
#include "Common/File/Path.h"
#include "Common/File/FileUtil.h"
#include "Common/Log.h"

namespace json {

// What rjson's events build: the value being filled at each depth, and where its next
// child goes.
struct JsonBuilder {
	enum { MAX_DEPTH = 64 };

	JsonReader *reader;
	JsonValue *container[MAX_DEPTH];
	JsonNode **tail[MAX_DEPTH];
	int depth = 0;
	const char *key = nullptr;
	bool rootDone = false;
	int line = 0;
	int column = 0;
	char error[128];

	const char *Copy(const char *str, size_t len) {
		char *copy = (char *)reader->allocate(len + 1);
		if (!copy)
			return nullptr;
		memcpy(copy, str, len);
		copy[len] = 0;
		return copy;
	}

	// The next value's place: the root, or a new node at the end of the open container.
	JsonValue *Place() {
		if (depth == 0) {
			if (rootDone)
				return nullptr;
			rootDone = true;
			return &reader->root_;
		}
		JsonNode *node = (JsonNode *)reader->allocate(sizeof(JsonNode));
		if (!node)
			return nullptr;
		new (node) JsonNode();
		if (key)
			node->key = key;
		key = nullptr;
		*tail[depth - 1] = node;
		tail[depth - 1] = &node->next;
		return &node->value;
	}

	bool Open(JsonTag tag) {
		if (depth >= MAX_DEPTH)
			return false;
		JsonValue *value = Place();
		if (!value)
			return false;
		value->tag = tag;
		container[depth] = value;
		tail[depth] = &value->first;
		depth++;
		return true;
	}

	static bool Member(void *context, const char *str, size_t len) {
		JsonBuilder *b = (JsonBuilder *)context;
		b->key = b->Copy(str, len);
		return b->key != nullptr;
	}
	static bool String(void *context, const char *str, size_t len) {
		JsonBuilder *b = (JsonBuilder *)context;
		const char *copy = b->Copy(str, len);
		JsonValue *value = copy ? b->Place() : nullptr;
		if (!value)
			return false;
		value->tag = JSON_STRING;
		value->string = copy;
		return true;
	}
	static bool Number(void *context, const char *str, size_t len) {
		JsonBuilder *b = (JsonBuilder *)context;
		JsonValue *value = b->Place();
		if (!value)
			return false;
		value->tag = JSON_NUMBER;
		value->number = rstrtod_len(str, len, nullptr);
		return true;
	}
	static bool StartObject(void *context) { return ((JsonBuilder *)context)->Open(JSON_OBJECT); }
	static bool StartArray(void *context) { return ((JsonBuilder *)context)->Open(JSON_ARRAY); }
	static bool End(void *context) {
		JsonBuilder *b = (JsonBuilder *)context;
		if (b->depth <= 0)
			return false;
		b->depth--;
		return true;
	}
	static bool Boolean(void *context, bool on) {
		JsonValue *value = ((JsonBuilder *)context)->Place();
		if (!value)
			return false;
		value->tag = on ? JSON_TRUE : JSON_FALSE;
		return true;
	}
	static bool Null(void *context) {
		JsonValue *value = ((JsonBuilder *)context)->Place();
		if (!value)
			return false;
		value->tag = JSON_NULL;
		return true;
	}
	static void Error(void *context, int line, int col, const char *error) {
		JsonBuilder *b = (JsonBuilder *)context;
		b->line = line;
		b->column = col;
		truncate_cpy(b->error, sizeof(b->error), error && error[0] ? error : "too deep, or out of memory");
	}
};

JsonReader::JsonReader(const std::string &filename) {
	buffer_ = (char *)g_VFS.ReadFile(filename.c_str(), &size_);
	if (!buffer_) {
		// Okay, try to read on the local file system
		buffer_ = (char *)File::ReadLocalFile(Path(filename), &size_);
	}
	if (buffer_) {
		parse();
	} else {
		ERROR_LOG(Log::IO, "Failed to read json file '%s'", filename.c_str());
	}
}

JsonReader::~JsonReader() {
	for (char *block : blocks_)
		free(block);
	free(buffer_);
}

void *JsonReader::allocate(size_t size) {
	size = (size + 15) & ~(size_t)15;
	if (blocks_.empty() || blockUsed_ + size > blockSize_) {
		// The tree of a text is a few times the text at most: one block usually does.
		size_t want = size_ * 4 + 4096;
		if (want < size)
			want = size;
		char *block = (char *)malloc(want);
		if (!block)
			return nullptr;
		blocks_.push_back(block);
		blockSize_ = want;
		blockUsed_ = 0;
	}
	void *p = blocks_.back() + blockUsed_;
	blockUsed_ += size;
	return p;
}

bool JsonReader::parse() {
	JsonBuilder builder;
	builder.reader = this;
	builder.error[0] = 0;
	root_ = JsonValue();
	// (text after the value is let be, as it always was)
	if (!rjson_parse_quick(buffer_, size_, &builder, RJSON_OPTION_ALLOW_TRAILING_DATA,
			&JsonBuilder::Member, &JsonBuilder::String, &JsonBuilder::Number,
			&JsonBuilder::StartObject, &JsonBuilder::End, &JsonBuilder::StartArray, &JsonBuilder::End,
			&JsonBuilder::Boolean, &JsonBuilder::Null, &JsonBuilder::Error)) {
		ERROR_LOG(Log::IO, "JSON error at line %d, column %d: %s", builder.line, builder.column, builder.error);
		root_ = JsonValue();
		return false;
	}
	ok_ = true;
	return true;
}

int JsonGet::numChildren() const {
	int count = 0;
	if (value_.getTag() == JSON_OBJECT || value_.getTag() == JSON_ARRAY) {
		for (auto it : value_) {
			(void)it;
			count++;
		}
	}
	return count;
}

const JsonNode *JsonGet::get(const char *child_name) const {
	if (!child_name) {
		ERROR_LOG(Log::IO, "JSON: Cannot get from null child name");
		return nullptr;
	}
	if (value_.getTag() != JSON_OBJECT) {
		return nullptr;
	}
	for (auto it : value_) {
		if (!strcmp(it->key, child_name)) {
			return it;
		}
	}
	return nullptr;
}

const JsonNode *JsonGet::get(const char *child_name, JsonTag type) const {
	const JsonNode *v = get(child_name);
	if (v && type == v->value.getTag())
		return v;
	return nullptr;
}

const char *JsonGet::getStringOrNull(const char *child_name) const {
	const JsonNode *val = get(child_name, JSON_STRING);
	if (val)
		return val->value.toString();
	ERROR_LOG(Log::IO, "String '%s' missing from node", child_name);
	return nullptr;
}

bool JsonGet::getString(const char *child_name, std::string *output) const {
	const JsonNode *val = get(child_name, JSON_STRING);
	if (!val) {
		return false;
	}
	*output = val->value.toString();
	return true;
}

const char *JsonGet::getStringOr(const char *child_name, const char *default_value) const {
	const JsonNode *val = get(child_name, JSON_STRING);
	if (!val)
		return default_value;
	return val->value.toString();
}

bool JsonGet::getStringVector(std::vector<std::string> *vec) const {
	vec->clear();
	if (value_.getTag() == JSON_ARRAY) {
		for (auto it : value_) {
			if (it->value.getTag() == JSON_STRING) {
				vec->push_back(it->value.toString());
			}
		}
		return true;
	} else {
		return false;
	}
}

double JsonGet::getFloat(const char *child_name) const {
	const JsonNode *val = get(child_name, JSON_NUMBER);
	if (!val) {
		ERROR_LOG(Log::IO, "Number '%s' missing from node", child_name);
		return 0.0;
	}
	return val->value.toNumber();
}

double JsonGet::getFloat(const char *child_name, double default_value) const {
	const JsonNode *val = get(child_name, JSON_NUMBER);
	if (!val)
		return default_value;
	return val->value.toNumber();
}

int JsonGet::getInt(const char *child_name) const {
	const JsonNode *val = get(child_name, JSON_NUMBER);
	if (!val) {
		ERROR_LOG(Log::IO, "Number '%s' missing from node", child_name);
		return 0;
	}
	return (int)val->value.toNumber();
}

int JsonGet::getInt(const char *child_name, int default_value) const {
	const JsonNode *val = get(child_name, JSON_NUMBER);
	if (!val)
		return default_value;
	return (int)val->value.toNumber();
}

bool JsonGet::getBool(const char *child_name) const {
	const JsonNode *val = get(child_name);
	if (!val) {
		ERROR_LOG(Log::IO, "Value '%s' missing from node", child_name);
		return false;
	}
	return val->value.getTag() == JSON_TRUE;
}

bool JsonGet::getBoolOr(const char *child_name, bool default_value) const {
	const JsonNode *val = get(child_name);
	if (val) {
		JsonTag tag = val->value.getTag();
		if (tag == JSON_TRUE)
			return true;
		if (tag == JSON_FALSE)
			return false;
	}
	return default_value;
}

}  // namespace json
