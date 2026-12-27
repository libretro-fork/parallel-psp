// Copyright (C) 2003 Dolphin Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official SVN repository and contact information can be found at
// http://code.google.com/p/dolphin-emu/

#pragma once

// Templates for save state serialization.  See Serializer.h.
#include <list>
#include "Common/Serialize/SerializeFuncs.h"

template<class T, class A>
void DoList(PointerWrap &p, std::list<T, A> &x, T &default_val) {
	u32 list_size = (u32)x.size();
	Do(p, list_size);
	// Guard against an attacker-controlled size driving a huge resize, same as DoVector.
	if (p.mode == PointerWrap::MODE_READ || p.mode == PointerWrap::MODE_VERIFY) {
		if (list_size > p.Remaining() / SerializeMinElemSize<T>()) {
			p.SetError(PointerWrap::ERROR_FAILURE);
			return;
		}
	}
	x.resize(list_size, default_val);

	for (T &elem : x)
		Do(p, elem);
}

template<class T, class A>
void Do(PointerWrap &p, std::list<T *, A> &x) {
	if (p.mode == PointerWrap::MODE_READ) {
		// The elements are owned (DoClass replaces them), and a shorter list would drop the rest.
		for (T *elem : x) {
			delete elem;
		}
		x.clear();
	}
	T *dv = nullptr;
	Do(p, x, dv);
}

template<class T, class A>
void Do(PointerWrap &p, std::list<T, A> &x) {
	T dv = T();
	DoList(p, x, dv);
}

template<class T, class A>
void Do(PointerWrap &p, std::list<T, A> &x, T &default_val) {
	DoList(p, x, default_val);
}
