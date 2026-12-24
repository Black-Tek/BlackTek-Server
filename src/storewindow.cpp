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

#include "storewindow.h"

#include "otpch.h"

#include "console.h"
#include "luascript.h"
#include "player.h"

#include <utility>

namespace BlackTek {

// ---------------------------------------------------------------------------
// StoreCategory
// ---------------------------------------------------------------------------

void StoreCategory::addProduct(
    uint32_t            id,
    const std::string&  name,
    uint32_t            price,
    const std::string&  icon,
    const std::string&  description)
{
    StoreProduct p;
    p.id          = id;
    p.name        = name;
    p.price       = price;
    p.description = description;
    p.icons       = { icon };
    products.emplace_back(std::move(p));
}

const StoreProduct* StoreCategory::getProductById(uint32_t id) const
{
    for (const auto& p : products)
    {
        if (p.id == id)
        {
            return &p;
        }
    }
    return nullptr;
}

bool StoreCategory::executePurchase(
    const PlayerPtr&    player,
    uint32_t            productId,
    uint8_t             offerType,
    const std::string&  param) const
{
    if (onPurchaseScriptId == -1 or not scriptInterface)
    {
        return false;
    }

    if (not scriptInterface->reserveScriptEnv())
    {
        BlackTek::Console::Error("[StoreCategory::executePurchase] Call stack overflow");
        return false;
    }

    ScriptEnvironment* env = scriptInterface->getScriptEnv();
    env->setScriptId(onPurchaseScriptId, scriptInterface);

    lua_State* L = scriptInterface->getLuaState();
    scriptInterface->pushFunction(onPurchaseScriptId);

    LuaScriptInterface::pushSharedPtr(L, player);
    LuaScriptInterface::setMetatable(L, -1, "Player");
    lua_pushinteger(L, static_cast<lua_Integer>(productId));
    lua_pushinteger(L, static_cast<lua_Integer>(offerType));
    LuaScriptInterface::pushString(L, param);

    return scriptInterface->callFunction(4);
}

bool StoreCategory::executeCanPurchase(
    const PlayerPtr&    player,
    uint32_t            productId,
    std::string&        outReason) const
{
    if (canPurchaseScriptId == -1)
    {
        return true;
    }
	outReason = "This purchase is temporarily unavailable.";
	if (not scriptInterface)
		return false;

    if (not scriptInterface->reserveScriptEnv())
    {
        BlackTek::Console::Error("[StoreCategory::executeCanPurchase] Call stack overflow");
        return false;
    }

    ScriptEnvironment* env = scriptInterface->getScriptEnv();
    env->setScriptId(canPurchaseScriptId, scriptInterface);

    lua_State* L = scriptInterface->getLuaState();
    scriptInterface->pushFunction(canPurchaseScriptId);

    LuaScriptInterface::pushSharedPtr(L, player);
    LuaScriptInterface::setMetatable(L, -1, "Player");
    lua_pushinteger(L, static_cast<lua_Integer>(productId));

    if (LuaScriptInterface::protectedCall(L, 2, 2) != 0)
    {
        LuaScriptInterface::reportError(nullptr, LuaScriptInterface::getString(L, -1));
        lua_pop(L, 1);
        scriptInterface->resetScriptEnv();
        return false;
    }

	const bool validResult = lua_isboolean(L, -2);
	const bool allowed = validResult and LuaScriptInterface::getBoolean(L, -2);
    if (not allowed and validResult and lua_isstring(L, -1))
    {
        outReason = LuaScriptInterface::getString(L, -1);
    }
    lua_pop(L, 2);
    scriptInterface->resetScriptEnv();
    return allowed;
}

// ---------------------------------------------------------------------------
// StoreWindow
// ---------------------------------------------------------------------------

StoreWindow::StoreWindow(std::string title)
    : title(std::move(title))
{}

void StoreWindow::setCoins(uint32_t bal, uint32_t trans)
{
	if (const auto activePlayer = active_open_player.lock())
	{
		activePlayer->setStoreCoins(bal, trans);
		return;
	}

	coins = bal;
	transferableCoins = trans;
}

StoreCategory* StoreWindow::addCategory(const std::string& name, const std::string& icon)
{
    auto cat    = std::make_unique<StoreCategory>();
    cat->name   = name;
    cat->icon   = icon;
    auto* ptr   = cat.get();
    categories.emplace_back(std::move(cat));
    return ptr;
}

StoreCategory* StoreWindow::getCategoryByName(const std::string& name)
{
    for (const auto& cat : categories)
    {
        if (cat->name == name)
        {
            return cat.get();
        }
    }
    return nullptr;
}

void StoreWindow::executeOnOpen(const PlayerPtr& player) const
{
    if (onOpenScriptId == -1 or not scriptInterface)
    {
        return;
    }

    if (not scriptInterface->reserveScriptEnv())
    {
        BlackTek::Console::Error("[StoreWindow::executeOnOpen] Call stack overflow");
        return;
    }

    ScriptEnvironment* env = scriptInterface->getScriptEnv();
    env->setScriptId(onOpenScriptId, scriptInterface);

    lua_State* L = scriptInterface->getLuaState();
    scriptInterface->pushFunction(onOpenScriptId);

    LuaScriptInterface::pushSharedPtr(L, player);
    LuaScriptInterface::setMetatable(L, -1, "Player");

	struct ActiveOpenGuard
	{
		PlayerWeakPtr&	slot;
		PlayerWeakPtr	previous;
		~ActiveOpenGuard() { slot = std::move(previous); }
	};

	ActiveOpenGuard guard{ active_open_player, std::exchange(active_open_player, player) };
	scriptInterface->callVoidFunction(1);
}

// ---------------------------------------------------------------------------
// StoreManager
// ---------------------------------------------------------------------------

StoreManager& StoreManager::getInstance()
{
    static StoreManager instance;
    return instance;
}

bool StoreManager::registerWindow(WindowPtr window)
{
    if (not window)
    {
        return false;
    }
    windows[static_cast<uint8_t>(window->getRequiredAccountType())] = window;
    return true;
}

StoreManager::WindowPtr StoreManager::getWindowForAccountType(AccountType_t type) const
{
    auto it = windows.find(static_cast<uint8_t>(type));
    if (it != windows.end())
    {
        return it->second;
    }
    // Fall back to the ACCOUNT_TYPE_NORMAL window so privileged accounts
    // (GOD, GM, etc.) still see the default store when no dedicated window
    // is registered for their account type.
    auto fallback = windows.find(static_cast<uint8_t>(ACCOUNT_TYPE_NORMAL));
    if (fallback != windows.end())
    {
        return fallback->second;
    }
    return nullptr;
}

void StoreManager::clear()
{
    windows.clear();
}

} // namespace BlackTek
