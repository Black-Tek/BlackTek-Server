/**
 * BlackTek Server Engine
 * https://github.com/Black-Tek/BlackTek-Server
 *
 * ============================================================================
 * COPYRIGHT & ATTRIBUTION NOTICE
 * ============================================================================
 *
 * Copyright (C) 2024-2026 BlackTek (Author: Codinablack)
 *
 * This file is an original BlackTek contribution, created since this project's
 * inception, and contains no code inherited from The Forgotten Server.
 * It is licensed solely under the MIT License (see the licensing/License file
 * in the project root for the full text).
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#pragma once

template<typename T>
class intrusive_ptr
{
	T* p_ = nullptr;

	void Add()  noexcept { if (p_) intrusive_ptr_add_ref(p_); }
	void Drop() noexcept { if (p_) intrusive_ptr_release(p_); }

public:
	using element_type = T;

	intrusive_ptr() noexcept = default;

	explicit intrusive_ptr(T* p, bool addRef = true) noexcept
		: p_(p)
	{
		if (addRef) Add();
	}

	intrusive_ptr(const intrusive_ptr& other) noexcept
		: p_(other.p_)
	{
		Add();
	}

	intrusive_ptr(intrusive_ptr&& other) noexcept
		: p_(other.p_)
	{
		other.p_ = nullptr;
	}

	~intrusive_ptr() noexcept { Drop(); }

	// other may be owned, directly or transitively, by p_ (e.g. `ptr = ptr->child`).
	// Acquire the new reference and swap it in before releasing the old pointer, so
	// dropping p_'s last reference can't destroy `other` out from under this call.
	intrusive_ptr& operator=(const intrusive_ptr& other) noexcept
	{
		T* next = other.p_;
		if (next)
			intrusive_ptr_add_ref(next);
		T* old = p_;
		p_ = next;
		if (old)
			intrusive_ptr_release(old);
		return *this;
	}

	intrusive_ptr& operator=(intrusive_ptr&& other) noexcept
	{
		if (this == &other)
			return *this;

		T* next = other.p_;
		other.p_ = nullptr;
		T* old = p_;
		p_ = next;
		if (old)
			intrusive_ptr_release(old);
		return *this;
	}

	// Release ownership without decrementing the reference count.
	// The caller becomes responsible for managing the object's lifetime.
	[[nodiscard]] T* release() noexcept
	{
		T* tmp = p_;
		p_ = nullptr;
		return tmp;
	}

	void reset() noexcept
	{
		T* old = p_;
		p_ = nullptr;
		if (old)
			intrusive_ptr_release(old);
	}

	[[nodiscard]] T& operator*()  const noexcept { return *p_; }
	[[nodiscard]] T* operator->() const noexcept { return p_; }
	[[nodiscard]] T* Get()        const noexcept { return p_; }
	[[nodiscard]] T* get()        const noexcept { return p_; }
	explicit operator bool()         const noexcept { return p_ != nullptr; }

	bool operator==(const intrusive_ptr& other) const noexcept { return p_ == other.p_; }
	bool operator!=(const intrusive_ptr& other) const noexcept { return p_ != other.p_; }
};