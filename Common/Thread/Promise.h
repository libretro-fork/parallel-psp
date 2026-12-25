#pragma once

#include <functional>

#include "Common/Thread/Channel.h"
#include "Common/Thread/Workers.h"

// Represents pending or actual data.
// Has ownership over the data. Single use.
// Poll/BlockUntilReady may be called from any number of threads at once; the value is
// immutable once delivered. Destruction belongs to the owner.
// TODO: Make movable?
template<class T>
class Promise {
public:
	// On a thread of its own. Never fails.
	static Promise<T> *Spawn(std::function<T()> fun) {
		Promise<T> *promise = CreateEmpty();
		promise->rx_->AddRef();
		workers_run_alone([](void *arg) {
			Job *job = (Job *)arg;
			job->tx->Send(job->fun());
			job->tx->Release();
			delete job;
		}, new Job{ std::move(fun), promise->rx_ });
		return promise;
	}

	static Promise<T> *AlreadyDone(T data) {
		Promise<T> *promise = new Promise<T>();
		promise->data_ = data;
		return promise;
	}

	static Promise<T> *CreateEmpty() {
		Promise<T> *promise = new Promise<T>();
		promise->rx_ = new Mailbox<T>();
		return promise;
	}

	~Promise() {
		if (rx_)
			rx_->Release();
	}

	// Returns T if the data is ready, nullptr if it's not.
	// Obviously, can only be used if T is nullable, otherwise it won't compile.
	T Poll() {
		if (!rx_)
			return data_;
		T data;
		if (rx_->Poll(&data))
			return data;
		return nullptr;
	}

	T BlockUntilReady() {
		if (!rx_)
			return data_;
		return rx_->Wait();
	}

	// For outside injection of data, when not using Spawn.
	void Post(T data) {
		rx_->Send(data);
	}

private:
	struct Job {
		std::function<T()> fun;
		Mailbox<T> *tx;
	};

	Promise() {}

	// Promise can only be constructed in Spawn (or AlreadyDone).
	T data_{};               // only for AlreadyDone
	Mailbox<T> *rx_ = nullptr;  // shared with the task; outlives every waiter
};
