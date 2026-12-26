// Copyright 2024 Black Tek Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#pragma once

#include <atomic>
#include <chrono>
#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <memory_resource>
#include <optional>
#include <queue>
#include <type_traits>
#include <utility>
#include <vector>

namespace BlackTek::Common
{
	class FrameArena
	{
		public:
			[[nodiscard]] static void* Allocate(const std::size_t bytes)
			{
				void* memory = resource->allocate(bytes, __STDCPP_DEFAULT_NEW_ALIGNMENT__);
				++live_count;
				++total_allocations;

				if (bytes > max_frame_size)
					max_frame_size = bytes;

				if (largest_block > 0 and bytes > largest_block)
					++oversize_count;

				return memory;
			}

			static void Deallocate(void* frame, const std::size_t bytes) noexcept
			{
				resource->deallocate(frame, bytes, __STDCPP_DEFAULT_NEW_ALIGNMENT__);

				if (live_count > 0)
					--live_count;
			}

			static void Bind(std::pmr::memory_resource* pool, const std::size_t largestBlock = 0) noexcept
			{
				if (not pool or live_count != 0)
					std::terminate();

				resource = pool;
				largest_block = largestBlock;
			}

			static void Unbind() noexcept
			{
				resource = std::pmr::new_delete_resource();
				largest_block = 0;
			}

			[[nodiscard]] static std::size_t Live() noexcept				{ return live_count; }
			[[nodiscard]] static std::size_t Oversize() noexcept			{ return oversize_count; }
			[[nodiscard]] static std::size_t MaxFrameSize() noexcept		{ return max_frame_size; }
			[[nodiscard]] static std::size_t TotalAllocations() noexcept	{ return total_allocations; }

		private:
			inline static std::pmr::memory_resource*	resource = std::pmr::new_delete_resource();
			inline static std::size_t					largest_block = 0;
			inline static std::size_t					live_count = 0;
			inline static std::size_t					oversize_count = 0;
			inline static std::size_t					max_frame_size = 0;
			inline static std::size_t					total_allocations = 0;
	};

	struct PooledFrame
	{
		static void* operator	new(const std::size_t bytes)							{ return FrameArena::Allocate(bytes); }
		static void operator	delete(void* frame, const std::size_t bytes) noexcept	{ FrameArena::Deallocate(frame, bytes); }
	};

	struct EventAwaiter
	{
		using ResumeFn = std::function<void()>;
		using RegisterFn = std::function<void(ResumeFn)>;

		RegisterFn	registerCallback;
		bool		ready = false;

		[[nodiscard]] bool await_ready() const noexcept { return ready; }
		void await_suspend(std::coroutine_handle<> h) const;
		void await_resume() const noexcept {}
	};

	struct TimerQueue
	{
		using Clock = std::chrono::steady_clock;
		using TimePoint = Clock::time_point;

		struct Entry
		{
			TimePoint				wake;
			std::coroutine_handle<>	handle;

			std::function<bool()> stillValid;
			bool destroyOnInvalid = false;

			[[nodiscard]] bool operator>(const Entry& other) const noexcept { return wake > other.wake; }
		};

		std::priority_queue<Entry, std::vector<Entry>, std::greater<>> queue;

		std::optional<std::coroutine_handle<>> currentlyResuming;

		void add(TimePoint when, std::coroutine_handle<> handle, std::function<bool()> stillValid = nullptr, bool destroyOnInvalid = false)
		{
			queue.push({ when, handle, std::move(stillValid), destroyOnInvalid });
		}

		void tick()
		{
			auto now = Clock::now();
			while (not queue.empty() and queue.top().wake <= now)
			{
				auto entry = queue.top();
				queue.pop();

				if (not entry.stillValid or entry.stillValid())
				{
					currentlyResuming = entry.handle;
					entry.handle.resume();
					currentlyResuming.reset();
				}
				else if (entry.destroyOnInvalid)
				{
					entry.handle.destroy();
				}
			}
		}
	};

	inline TimerQueue g_timer_queue;

	struct SleepFor
	{
		uint32_t ms;
		std::function<bool()> stillValid = nullptr;
		bool		destroyOnInvalid = false;
		TimerQueue*	timerQueue = &g_timer_queue;

		[[nodiscard]] bool await_ready() const noexcept { return ms == 0; }

		void await_suspend(std::coroutine_handle<> handle) const
		{
			timerQueue->add(TimerQueue::Clock::now() + std::chrono::milliseconds(ms), handle, stillValid, destroyOnInvalid);
		}

		void await_resume() const noexcept {}
	};

	struct CoroTask
	{
		struct promise_type
		{
			CoroTask get_return_object() noexcept { return {}; }
			std::suspend_never initial_suspend() noexcept { return {}; }
			std::suspend_never final_suspend() noexcept { return {}; }
			void return_void() noexcept	{}
			void unhandled_exception()	{ std::terminate(); }
		};
	};

	class OwnedTask
	{
		public:
			struct promise_type
			{
				OwnedTask get_return_object() noexcept { return OwnedTask{ std::coroutine_handle<promise_type>::from_promise(*this) }; }
				std::suspend_never initial_suspend() noexcept { return {}; }
				std::suspend_always final_suspend() noexcept { return {}; }
				void return_void() noexcept	{}
				void unhandled_exception()	{ std::terminate(); }
			};

			OwnedTask() noexcept = default;
			OwnedTask(const OwnedTask&) = delete;
			OwnedTask& operator=(const OwnedTask&) = delete;
			OwnedTask(OwnedTask&& other) noexcept : handle(std::exchange(other.handle, {})) {}

			OwnedTask& operator=(OwnedTask&& other) noexcept
			{
				if (this != &other)
				{
					Reset();
					handle = std::exchange(other.handle, {});
				}
				return *this;
			}

			~OwnedTask() { Reset(); }

			[[nodiscard]] bool Done() const noexcept { return handle and handle.done(); }

			void Reset() noexcept
			{
				if (handle)
					std::exchange(handle, {}).destroy();
			}

		private:
			explicit OwnedTask(const std::coroutine_handle<promise_type> owned) noexcept : handle(owned) {}

			std::coroutine_handle<promise_type> handle;
	};

	class PooledTask
	{
		public:
			struct promise_type : PooledFrame
			{
				std::exception_ptr stored_exception;

				PooledTask get_return_object() noexcept { return PooledTask{ std::coroutine_handle<promise_type>::from_promise(*this) }; }
				std::suspend_always initial_suspend() noexcept { return {}; }
				std::suspend_always final_suspend() noexcept { return {}; }
				void return_void() noexcept			{}
				void unhandled_exception() noexcept	{ stored_exception = std::current_exception(); }
			};

			using HandleType = std::coroutine_handle<promise_type>;

			PooledTask() noexcept = default;
			PooledTask(const PooledTask&) = delete;
			PooledTask& operator=(const PooledTask&) = delete;
			PooledTask(PooledTask&& other) noexcept : handle(std::exchange(other.handle, {})) {}

			PooledTask& operator=(PooledTask&& other) noexcept
			{
				if (this != &other)
				{
					Reset();
					handle = std::exchange(other.handle, {});
				}
				return *this;
			}

			~PooledTask() { Reset(); }

			[[nodiscard]] bool						Valid() const noexcept		{ return static_cast<bool>(handle); }
			[[nodiscard]] bool						Done() const noexcept		{ return handle and handle.done(); }
			[[nodiscard]] std::coroutine_handle<>	RawHandle() const noexcept	{ return handle; }

			[[nodiscard]] std::exception_ptr TakeException() noexcept
			{
				if (not handle)
					return nullptr;

				return std::exchange(handle.promise().stored_exception, nullptr);
			}

			void Reset() noexcept
			{
				if (handle)
					std::exchange(handle, {}).destroy();
			}

		private:
			explicit PooledTask(const HandleType owned) noexcept : handle(owned) {}

			HandleType handle;
	};

	using BrainTask = PooledTask;
	using SlotTask = PooledTask;

	static_assert(std::is_base_of_v<PooledFrame, BrainTask::promise_type>);
	static_assert(std::is_base_of_v<PooledFrame, SlotTask::promise_type>);

	namespace Detail
	{
		template <typename T>
		struct CoroCallResult
		{
			std::optional<T> value;
			void return_value(T result) { value = std::move(result); }
		};

		template <>
		struct CoroCallResult<void>
		{
			void return_void() noexcept {}
		};
	}

	template <typename T = void>
	struct CoroCall
	{
		struct promise_type : Detail::CoroCallResult<T>
		{
			std::coroutine_handle<>	continuation = std::noop_coroutine();
			std::exception_ptr		stored_exception;

			CoroCall get_return_object() noexcept
			{
				return CoroCall{ std::coroutine_handle<promise_type>::from_promise(*this) };
			}

			std::suspend_always initial_suspend() noexcept { return {}; }

			struct FinalAwaiter
			{
				[[nodiscard]] bool await_ready() const noexcept { return false; }

				std::coroutine_handle<> await_suspend(std::coroutine_handle<promise_type> h) const noexcept
				{
					return h.promise().continuation;
				}

				void await_resume() const noexcept {}
			};

			FinalAwaiter final_suspend() noexcept { return {}; }
			void unhandled_exception() noexcept { stored_exception = std::current_exception(); }
		};

		using Handle = std::coroutine_handle<promise_type>;

		Handle handle;

		explicit CoroCall(Handle h) noexcept : handle(h) {}
		CoroCall(const CoroCall&) = delete;
		CoroCall& operator=(const CoroCall&) = delete;
		CoroCall(CoroCall&& other) noexcept : handle(std::exchange(other.handle, {})) {}

		CoroCall& operator=(CoroCall&& other) noexcept
		{
			if (this != &other)
			{
				if (handle)
					handle.destroy();

				handle = std::exchange(other.handle, {});
			}
			return *this;
		}

		~CoroCall()
		{
			if (handle)
				handle.destroy();
		}

		[[nodiscard]] bool await_ready() const noexcept { return false; }

		std::coroutine_handle<> await_suspend(std::coroutine_handle<> awaitingCoroutine) noexcept
		{
			handle.promise().continuation = awaitingCoroutine;
			return handle;
		}

		T await_resume()
		{
			if (handle.promise().stored_exception)
				std::rethrow_exception(handle.promise().stored_exception);

			if constexpr (not std::is_void_v<T>)
				return std::move(*handle.promise().value);
		}
	};
}