// Copyright 2024 Black Tek Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#pragma once

#include <concepts>
#include <initializer_list>
#include <utility>
#include <algorithm>
#include <optional>
#include "gtl/vector.hpp"

namespace BlackTek::Containers
{

	template <typename T, typename Hash = gtl::Hash<T>, typename Eq = std::equal_to<T>>
	class SortableVector
	{
		public:
			using value_type = T;
			using vector_type = gtl::vector<T>;
			using set_type = gtl::flat_hash_set<T, Hash, Eq>;
			using size_type = typename vector_type::size_type;
			using iterator = typename vector_type::iterator;
			using const_iterator = typename vector_type::const_iterator;

			constexpr SortableVector() = default;
			constexpr ~SortableVector() = default;

			constexpr SortableVector(const SortableVector&) = default;
			constexpr SortableVector(SortableVector&&) noexcept = default;
			constexpr SortableVector& operator	=(const SortableVector&) = default;
			constexpr SortableVector& operator	=(SortableVector&&) noexcept = default;

			constexpr SortableVector(std::initializer_list<T> list)
			{
				reserve(list.size());

				for (const auto& entry : list)
					push_back(entry);
			}

			[[nodiscard]] constexpr iterator		begin() noexcept		{ return base_container.begin(); }
			[[nodiscard]] constexpr const_iterator	begin() const noexcept	{ return base_container.begin(); }
			[[nodiscard]] constexpr const_iterator	cbegin() const noexcept	{ return base_container.cbegin(); }
			[[nodiscard]] constexpr iterator		end() noexcept			{ return base_container.end(); }
			[[nodiscard]] constexpr const_iterator	end() const noexcept	{ return base_container.end(); }
			[[nodiscard]] constexpr const_iterator	cend() const noexcept	{ return base_container.cend(); }
			[[nodiscard]] constexpr bool			empty() const noexcept	{ return base_container.empty(); }
			[[nodiscard]] constexpr size_type		size() const noexcept	{ return base_container.size(); }

			constexpr void reserve(size_type capacity)
			{
				base_container.reserve(capacity);
				index_table.reserve(capacity);
			}

			constexpr void clear() noexcept
			{
				base_container.clear();
				index_table.clear();
			}

			template <typename K>
			[[nodiscard]] constexpr bool contains(const K& value) const { return index_table.contains(value); }

			constexpr bool push_back(const T& value)
			{
				auto [it, inserted] = index_table.insert(value);

				if (inserted)
					base_container.push_back(value);

				return inserted;
			}

			constexpr bool push_back(T and value)
			{
				auto [it, inserted] = index_table.insert(value);

				if (inserted)
					base_container.push_back(std::move(value));

				return inserted;
			}

			template <typename... Args>
			constexpr bool emplace_back(Args&&... args)
			{
				T temp(std::forward<Args>(args)...);
				auto [it, inserted] = index_table.insert(temp);

				if (inserted)
					base_container.push_back(std::move(temp));

				return inserted;
			}

			template <typename K>
			constexpr bool erase(const K& value)
			{
				auto set_iterator = index_table.find(value);

				if (set_iterator == index_table.end())
					return false;

				base_container.erase(std::remove(base_container.begin(), base_container.end(), *set_iterator), base_container.end());
				index_table.erase(set_iterator);
				return true;
			}

			constexpr iterator erase(const_iterator position)
			{
				if (position == base_container.end())
					return base_container.end();

				index_table.erase(*position);
				return base_container.erase(position);
			}

			constexpr iterator erase(const_iterator first, const_iterator last)
			{
				for (auto it = first; it != last; ++it)
					index_table.erase(*it);

				return base_container.erase(first, last);
			}

			template <typename K>
			constexpr bool erase_unordered(const K& value)
			{
				auto set_iterator = index_table.find(value);

				if (set_iterator == index_table.end())
					return false;

				auto vec_iterator = std::find(base_container.begin(), base_container.end(), *set_iterator);

				if (vec_iterator != base_container.end())
				{
					*vec_iterator = std::move(base_container.back());
					base_container.pop_back();
				}

				index_table.erase(set_iterator);
				return true;
			}

	// Returns iterator pointing to the element now occupying 'position'
	constexpr iterator erase_unordered(const_iterator position)
	{
		auto index = std::distance(base_container.cbegin(), position);
		auto non_const_it = base_container.begin() + index;

		if (non_const_it == base_container.end())
			return base_container.end();

		index_table.erase(*non_const_it);

		if (non_const_it != base_container.end() - 1)
		{
			*non_const_it = std::move(base_container.back());
			base_container.pop_back();
			return non_const_it;
		}

		base_container.pop_back();
		return base_container.end();
	}

	template <typename Comparator>
	constexpr void sort(Comparator comparator) { std::ranges::sort(base_container, comparator); }

	constexpr void sort() { std::ranges::sort(base_container); }

	constexpr std::optional<T> pop()
	{
		if (base_container.empty())
			return std::nullopt;

		auto value = std::move(base_container.front());
		index_table.erase(value);
		base_container.erase(base_container.begin());
		return value;
	}

	template <typename Predicate>
	constexpr vector_type pop_if(Predicate predicate)
	{
		auto matched = std::ranges::stable_partition(base_container, [&](const T& value) { return not predicate(value); });

		vector_type popped(std::make_move_iterator(matched.begin()), std::make_move_iterator(matched.end()));

		for (const auto& value : popped)
			index_table.erase(value);

		base_container.erase(matched.begin(), base_container.end());
		return popped;
	}

	[[nodiscard]] constexpr const T& operator[](size_type index) const { return base_container[index]; }
	[[nodiscard]] constexpr const vector_type& get_vector() const noexcept { return base_container; }

private:
	vector_type	base_container;
	set_type	index_table;
	};

}