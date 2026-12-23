#pragma once

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "Common/Common.h"

// The tree a JSON text parses to, read with libretro-common's rjson (formats/rjson.h).
// A value's children, an object's members or an array's elements, are a list in the
// order the text has them; JsonReader owns every node and string.
enum JsonTag {
	JSON_NUMBER = 0,
	JSON_STRING,
	JSON_ARRAY,
	JSON_OBJECT,
	JSON_TRUE,
	JSON_FALSE,
	JSON_NULL = 0xF
};

struct JsonNode;

struct JsonValue {
	JsonTag tag = JSON_NULL;
	double number = 0.0;
	const char *string = "";
	JsonNode *first = nullptr;

	JsonValue() {}
	JsonValue(JsonTag t) : tag(t) {}

	JsonTag getTag() const { return tag; }
	double toNumber() const { return number; }
	const char *toString() const { return string; }
	JsonNode *toNode() const { return first; }
};

struct JsonNode {
	JsonValue value;
	JsonNode *next = nullptr;
	const char *key = "";
};

struct JsonIterator {
	JsonNode *p;
	void operator++() { p = p->next; }
	bool operator!=(const JsonIterator &other) const { return p != other.p; }
	JsonNode *operator*() const { return p; }
	JsonNode *operator->() const { return p; }
};

inline JsonIterator begin(const JsonValue &value) { return JsonIterator{ value.toNode() }; }
inline JsonIterator end(const JsonValue &) { return JsonIterator{ nullptr }; }

namespace json {

struct JsonGet {
	JsonGet(const JsonValue &value) : value_(value) {}

	int numChildren() const;
	const JsonNode *get(const char *child_name) const;
	const JsonNode *get(const char *child_name, JsonTag type) const;
	const JsonNode *getArray(const char *child_name) const {
		return get(child_name, JSON_ARRAY);
	}
	const JsonGet getDict(const char *child_name) const {
		const JsonNode *node = get(child_name, JSON_OBJECT);
		return node ? JsonGet(node->value) : JsonGet(JSON_NULL);
	}
	const char *getStringOrNull(const char *child_name) const;
	const char *getStringOr(const char *child_name, const char *default_value) const;
	bool getString(const char *child_name, std::string *output) const;
	bool getStringVector(std::vector<std::string> *vec) const;
	double getFloat(const char *child_name) const;
	double getFloat(const char *child_name, double default_value) const;
	int getInt(const char *child_name) const;
	int getInt(const char *child_name, int default_value) const;
	bool getBool(const char *child_name) const;
	bool getBoolOr(const char *child_name, bool default_value) const;

	bool hasChild(const char *child_name, JsonTag child_type) const {
		return get(child_name, child_type) != nullptr;
	}

	operator bool() const {
		return value_.getTag() != JSON_NULL;
	}

	JsonValue value_;
};

// Easy-wrapper
class JsonReader {
public:
	JsonReader(const std::string &filename);
	// Makes a copy, after this returns you can free the input buffer. Zero termination is not necessary.
	JsonReader(const char *data, size_t size) {
		buffer_ = (char *)malloc(size + 1);
		if (buffer_) {
			memcpy(buffer_, data, size);
			buffer_[size] = 0;
			size_ = size;
			parse();
		}
	}
	~JsonReader();

	bool ok() const { return ok_; }

	JsonGet root() { return root_.getTag() == JSON_OBJECT ? JsonGet(root_) : JsonGet(JSON_NULL); }
	const JsonValue rootArray() const { return root_.getTag() == JSON_ARRAY ? root_ : JSON_NULL; }

	const JsonValue rootValue() const { return root_; }

private:
	bool parse();

	// Nodes and strings come out of these blocks, which go together.
	void *allocate(size_t size);
	friend struct JsonBuilder;

	char *buffer_ = nullptr;
	size_t size_ = 0;
	std::vector<char *> blocks_;
	size_t blockUsed_ = 0;
	size_t blockSize_ = 0;
	JsonValue root_;
	bool ok_ = false;

	DISALLOW_COPY_AND_ASSIGN(JsonReader);
};

}  // namespace json
