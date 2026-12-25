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

#include "signals.h"

#include "otpch.h"

#include "configmanager.h"
#include "console.h"
#include "databasetasks.h"
#include "events.h"
#include "game.h"
#include "globalevent.h"
#include "monster.h"
#include "mounts.h"
#include "quests.h"
#include "raids.h"
#include "scheduler.h"
#include "spells.h"
#include "talkaction.h"
#include "tasks.h"

#include <atomic>
#include <csignal>

extern Scheduler g_scheduler;
extern DatabaseTasks g_databaseTasks;
extern Dispatcher g_dispatcher;

extern ConfigManager g_config;
extern Monsters g_monsters;
extern TalkActions* g_talkActions;
extern Spells* g_spells;
extern Game g_game;
extern CreatureEvents* g_creatureEvents;
extern GlobalEvents* g_globalEvents;
extern Events* g_events;
extern Chat* g_chat;
extern LuaEnvironment g_luaEnvironment;

namespace
{
	std::atomic<bool> shutdownComplete{ false };

#ifndef _WIN32
	void sigusr1Handler()
	{
		BlackTek::Console::Info("SIGUSR1 received, saving the game state...");
		g_globalEvents->save();
		g_game.saveGameState();
	}

	void sighupHandler()
	{
		BlackTek::Console::Info("SIGHUP received, reloading config files...");

		g_game.reload(RELOAD_TYPE_ALL);
		BlackTek::Console::Info("Reloaded game data.");

		g_luaEnvironment.loadFile("data/global.lua");
		BlackTek::Console::Info("Reloaded global.lua.");

		lua_gc(g_luaEnvironment.getLuaState(), LUA_GCCOLLECT, 0);
	}
	#else
	void sigbreakHandler()
	{
		BlackTek::Console::Error("SIGBREAK received, shutting game server down...");
		g_game.setGameState(GAME_STATE_SHUTDOWN);
	}
	#endif

	void sigtermHandler()
	{
		BlackTek::Console::Error("SIGTERM received, shutting game server down...");
		g_game.setGameState(GAME_STATE_SHUTDOWN);
	}

	void sigintHandler()
	{
		BlackTek::Console::Error("SIGINT received, shutting game server down...");
		g_game.setGameState(GAME_STATE_SHUTDOWN);
	}

	void dispatchSignalHandler(int signal)
	{
		switch(signal) {
			case SIGINT:
				g_dispatcher.addTask(createTask(sigintHandler));
				break;
			case SIGTERM:
				g_dispatcher.addTask(createTask(sigtermHandler));
				break;
	#ifndef _WIN32
			case SIGHUP:
				g_dispatcher.addTask(createTask(sighupHandler));
				break;
			case SIGUSR1:
				g_dispatcher.addTask(createTask(sigusr1Handler));
				break;
	#endif
			default:
				break;
		}
	}

}

Signals::Signals(boost::asio::io_context& context): set(context)
{
	set.add(SIGINT);
	set.add(SIGTERM);
#ifndef _WIN32
	set.add(SIGUSR1);
	set.add(SIGHUP);
#else
	// Here we register a Windows console control handler for Ctrl+Break, window close, logoff,
	// and shutdown events. Windows invokes this in a dedicated thread and terminates the
	// process when the handler returns (or after 5 seconds), so we block until all
	// threads have joined. CTRL_C_EVENT is intentionally left to the boost::asio
	// signal_set above, which translates it to SIGINT.
	SetConsoleCtrlHandler([](DWORD ctrlType) -> BOOL {
		switch (ctrlType) {
			case CTRL_BREAK_EVENT:
			case CTRL_CLOSE_EVENT:
			case CTRL_LOGOFF_EVENT:
			case CTRL_SHUTDOWN_EVENT:
				g_dispatcher.addTask(createTask(sigbreakHandler));
				shutdownComplete.wait(false, std::memory_order_acquire);
				return TRUE;
			default:
				return FALSE;
		}
	}, TRUE);
#endif

	asyncWait();
}

void Signals::notifyShutdownComplete()
{
	shutdownComplete.store(true, std::memory_order_release);
	shutdownComplete.notify_all();
}

void Signals::asyncWait()
{
	set.async_wait([this](const boost::system::error_code& err, int signal) {
		if (err) {
			std::cerr << "Signal handling error: "  << err.message() << std::endl;
			return;
		}
		dispatchSignalHandler(signal);
		asyncWait();
	});
}
