/**
 * BlackTek Server Engine
 * https://github.com/Black-Tek/BlackTek-Server
 *
 * ============================================================================
 * COPYRIGHT & ATTRIBUTION NOTICE
 * ============================================================================
 *
 * Upstream Copyright:
 *   Copyright (C) The Forgotten Server Authors
 *   Governed by the GNU General Public License v2.0 (GPL-2.0)
 *
 * Modifications & BlackTek Core Additions:
 *   Copyright (C) 2024-2026 BlackTek (Author: Codinablack)
 *
 * ============================================================================
 * DUAL LICENSING & TRANSITION NOTICE
 * ============================================================================
 *
 * This file contains original code from The Forgotten Server alongside substantial
 * modifications and new architecture by BlackTek.
 *
 * To facilitate the project's long-term goal of transitioning the codebase to a
 * fully permissive MIT License:
 *
 * 1. All original TFS source lines remain governed by GPL-2.0.
 * 2. All contributions, modifications, and new additions authored by BlackTek
 *    are dual-licensed under both the MIT License and GPL-2.0.
 * 3. Downstream users distributing this combined codebase must comply with
 *    the GPL-2.0 requirements as long as original upstream TFS code remains.
 *
 * Once an individual module or file has been completely refactored or rewritten
 * such that no original TFS code remains, the file will be relicensed solely
 * under the MIT License.
 *
 * See licensing/original codebase/GNU-GPL (GPL-2.0) and licensing/License (MIT)
 * in the project root for the full texts.
 */

#include "otpch.h"

#include "databasetasks.h"
#include "tasks.h"

extern Dispatcher g_dispatcher;

bool DatabaseTasks::start()
{
	if (not db.connect())
	{
		return false;
	}
	{
		std::lock_guard<std::mutex> guard{ taskLock };
		workerActive = true;
	}
	ThreadHolder::start();
	return true;
}

void DatabaseTasks::threadMain()
{
	std::unique_lock<std::mutex> taskLockUnique(taskLock);
	while (true)
	{
		taskSignal.wait(taskLockUnique, [this]()
		{
			return not tasks.empty() or getState() == THREAD_STATE_TERMINATED;
		});

		if (tasks.empty())
		{
			if (getState() == THREAD_STATE_TERMINATED)
			{
				break;
			}
			continue;
		}

		DatabaseTask task = std::move(tasks.front());
		tasks.pop_front();
		runningTask = true;
		taskLockUnique.unlock();

		runTask(task);

		taskLockUnique.lock();
		runningTask = false;
		if (tasks.empty())
		{
			flushSignal.notify_all();
		}
	}

	workerActive = false;
	flushSignal.notify_all();
}

void DatabaseTasks::addTask(std::string query, std::function<void(DBResult_ptr, bool)> callback/* = nullptr*/, bool store/* = false*/)
{
	bool signal = false;
	taskLock.lock();
	if (getState() == THREAD_STATE_RUNNING) {
		signal = tasks.empty();
		tasks.emplace_back(std::move(query), std::move(callback), store);
	}
	taskLock.unlock();

	if (signal) {
		taskSignal.notify_one();
	}
}

void DatabaseTasks::runTask(const DatabaseTask& task)
{
	bool success;
	DBResult_ptr result;
	if (task.store) {
		result = db.storeQuery(task.query);
		success = true;
	} else {
		result = nullptr;
		success = db.executeQuery(task.query);
	}

	if (task.callback) {
		g_dispatcher.addTask(createTask([=, callback = task.callback]() { callback(result, success); }));
	}
}

void DatabaseTasks::flush()
{
	std::unique_lock<std::mutex> guard{ taskLock };
	if (workerActive)
	{
		taskSignal.notify_one();
		flushSignal.wait(guard, [this]()
		{
			return (tasks.empty() and not runningTask) or not workerActive;
		});
	}

	while (not tasks.empty())
	{
		auto task = std::move(tasks.front());
		tasks.pop_front();
		guard.unlock();
		runTask(task);
		guard.lock();
	}
}

void DatabaseTasks::shutdown()
{
	{
		std::lock_guard<std::mutex> guard{ taskLock };
		setState(THREAD_STATE_TERMINATED);
	}
	taskSignal.notify_one();
	flush();
}
