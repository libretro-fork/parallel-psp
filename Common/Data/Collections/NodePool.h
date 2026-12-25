#pragma once

#include <cstddef>
#include <list>
#include <new>

// Allocator for the small std::lists the emulated kernel pushes to every frame (GE interrupts,
// display lists): a freed node is kept and handed out again, so a list in steady state takes
// nothing from the heap. Nodes are carved from blocks that go with the core itself: a list has
// to be empty by then.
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
		if (!pool_.free) {
			// The first node links the blocks, the others go on the free list.
			Node *block = static_cast<Node *>(::operator new((BlockNodes + 1) * sizeof(Node)));
			block[0].next = pool_.blocks;
			pool_.blocks = block;
			for (size_t i = 1; i <= BlockNodes; i++) {
				block[i].next = pool_.free;
				pool_.free = &block[i];
			}
		}
		Node *node = pool_.free;
		pool_.free = node->next;
		return reinterpret_cast<T *>(node);
	}

	void deallocate(T *p, size_t n) noexcept {
		if (n != 1) {
			::operator delete(p);
			return;
		}
		Node *node = reinterpret_cast<Node *>(p);
		node->next = pool_.free;
		pool_.free = node;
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
	struct Pool {
		Node *free = nullptr;
		Node *blocks = nullptr;
		~Pool() {
			while (blocks) {
				Node *next = blocks->next;
				::operator delete(blocks);
				blocks = next;
			}
		}
	};
	static inline Pool pool_;
};

template <class T, class Tag>
using PooledList = std::list<T, PooledNodeAllocator<T, Tag>>;
