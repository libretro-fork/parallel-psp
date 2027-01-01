// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <functional>
#include <utility>

#include <rthreads/rthreads.h>

// A thread for a test, which has to join it
class Thread {
public:
	Thread() {}
	explicit Thread(std::function<void()> func) : thread_(sthread_create(Enter, new std::function<void()>(std::move(func)))) {}
	Thread(Thread &&other) : thread_(other.thread_) { other.thread_ = nullptr; }
	Thread &operator=(Thread &&other) {
		std::swap(thread_, other.thread_);
		return *this;
	}
	bool joinable() const { return thread_ != nullptr; }
	void join() {
		sthread_join(thread_);
		thread_ = nullptr;
	}

private:
	static void Enter(void *arg) {
		std::function<void()> *func = (std::function<void()> *)arg;
		(*func)();
		delete func;
	}

	sthread_t *thread_ = nullptr;
};
