#pragma once

#include <cstddef>
#include <list>
#include <new>

// Allocator for the small std::lists the emulated kernel pushes to every frame (GE interrupts,
// display lists): a freed node is kept and handed out again, so a list in steady state takes
// nothing from the heap. Nodes are carved from blocks that are never returned.
//
// Each Tag has its own pool and no lock: give every list its own Tag, and the pool is touched
// by the same thread as the list.
template <class T, class Tag, size_t BlockNodes = 64>
class PooledNodeAllocator {
public:
	typedef T value_type;

	template <class U>
	struct rebind {
		typedef PooledNodeAllocator<U, Tag, BlockNodes> other;
	};

	PooledNodeAllocator() noexcept {}
	template <class U>
	PooledNodeAllocator(const PooledNodeAllocator<U, Tag, BlockNodes> &) noexcept {}

	T *allocate(size_t n) {
		if (n != 1)
			return static_cast<T *>(::operator new(n * sizeof(T)));
		if (!free_) {
			// One block: every node in it goes on the free list.
			Node *block = static_cast<Node *>(::operator new(BlockNodes * sizeof(Node)));
			for (size_t i = 0; i < BlockNodes; i++) {
				block[i].next = free_;
				free_ = &block[i];
			}
		}
		Node *node = free_;
		free_ = node->next;
		return reinterpret_cast<T *>(node);
	}

	void deallocate(T *p, size_t n) noexcept {
		if (n != 1) {
			::operator delete(p);
			return;
		}
		Node *node = reinterpret_cast<Node *>(p);
		node->next = free_;
		free_ = node;
	}

	template <class U>
	bool operator==(const PooledNodeAllocator<U, Tag, BlockNodes> &) const noexcept { return true; }
	template <class U>
	bool operator!=(const PooledNodeAllocator<U, Tag, BlockNodes> &) const noexcept { return false; }

private:
	union Node {
		Node *next;
		alignas(T) unsigned char storage[sizeof(T)];
	};
	static inline Node *free_ = nullptr;
};

template <class T, class Tag>
using PooledList = std::list<T, PooledNodeAllocator<T, Tag>>;
