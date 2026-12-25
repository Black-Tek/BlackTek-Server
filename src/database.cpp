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

#include "configmanager.h"
#include "console.h"
#include "database.h"

#include <mysql/errmsg.h>
#include <vector>

extern ConfigManager g_config;

Database::~Database()
{
	if (handle != nullptr) {
		mysql_close(handle);
	}
}

bool Database::connect()
{
	// connection handle initialization
	handle = mysql_init(nullptr);
	if (!handle) {
		BlackTek::Console::Database::Error("Failed to initialize MySQL connection handle.");
		return false;
	}

	// automatic reconnect
	bool reconnect = true;
	mysql_options(handle, MYSQL_OPT_RECONNECT, &reconnect);

	constexpr unsigned int timeoutSeconds = 30;
	mysql_options(handle, MYSQL_OPT_READ_TIMEOUT, &timeoutSeconds);
	mysql_options(handle, MYSQL_OPT_WRITE_TIMEOUT, &timeoutSeconds);

	// connects to database
	if (!mysql_real_connect(handle, g_config.GetString(ConfigManager::MYSQL_HOST).c_str(), g_config.GetString(ConfigManager::MYSQL_USER).c_str(), g_config.GetString(ConfigManager::MYSQL_PASS).c_str(), g_config.GetString(ConfigManager::MYSQL_DB).c_str(), g_config.GetNumber(ConfigManager::SQL_PORT), g_config.GetString(ConfigManager::MYSQL_SOCK).c_str(), 0)) {
		BlackTek::Console::Database::Error("MySQL Error Message: {}", mysql_error(handle));
		return false;
	}

	DBResult_ptr result = storeQuery("SHOW VARIABLES LIKE 'max_allowed_packet'");
	if (result) {
		maxPacketSize = result->getNumber<uint64_t>("Value");
	}
	return true;
}

bool Database::beginTransaction()
{
	databaseLock.lock();
	if (not executeQuery("BEGIN"))
	{
		databaseLock.unlock();
		return false;
	}

	return true;
}

bool Database::rollback()
{
	if (mysql_rollback(handle) != 0) {
		std::cout << "[Error - mysql_rollback] Message: " << mysql_error(handle) << std::endl;
		databaseLock.unlock();
		return false;
	}

	databaseLock.unlock();
	return true;
}

bool Database::commit()
{
	if (mysql_commit(handle) != 0) {
		std::cout << "[Error - mysql_commit] Message: " << mysql_error(handle) << std::endl;
		databaseLock.unlock();
		return false;
	}

	databaseLock.unlock();
	return true;
}

bool Database::executeQuery(const std::string& query)
{
	static constexpr int MAX_RETRIES = 10;
	bool success = true;

	// executes the query
	databaseLock.lock();

	int retries = 0;
	while (mysql_real_query(handle, query.c_str(), query.length()) != 0) {
		BlackTek::Console::Database::Error("[mysql_real_query] Query: {}\nMessage: {}", query.substr(0, 256), mysql_error(handle));
		auto error = mysql_errno(handle);
		if ((error != CR_SERVER_LOST and error != CR_SERVER_GONE_ERROR and error != CR_CONN_HOST_ERROR and error != 1053 /*ER_SERVER_SHUTDOWN*/ and error != CR_CONNECTION_ERROR) or ++retries >= MAX_RETRIES)
		{
			success = false;
			break;
		}
		std::this_thread::sleep_for(std::chrono::seconds(1));
	}

	MYSQL_RES* m_res = success ? mysql_store_result(handle) : nullptr;
	databaseLock.unlock();

	if (m_res) {
		mysql_free_result(m_res);
	}

	return success;
}

DBResult_ptr Database::storeQuery(const std::string& query)
{
	static constexpr int MAX_RETRIES = 10;
	auto isRetryableError = [](unsigned int error) noexcept
	{
		return error == CR_SERVER_LOST or error == CR_SERVER_GONE_ERROR or error == CR_CONN_HOST_ERROR or error == 1053/*ER_SERVER_SHUTDOWN*/
			or error == CR_CONNECTION_ERROR;
	};

	databaseLock.lock();

	MYSQL_RES* res = nullptr;
	for (int attempt = 0; attempt < MAX_RETRIES; ++attempt)
	{
		if (mysql_real_query(handle, query.c_str(), query.length()) != 0)
		{
			BlackTek::Console::Database::Error("[mysql_real_query] Query: {}\nMessage: {}", query.substr(0, 256), mysql_error(handle));
			if (not isRetryableError(mysql_errno(handle)) or attempt + 1 >= MAX_RETRIES)
			{
				databaseLock.unlock();
				return nullptr;
			}
			std::this_thread::sleep_for(std::chrono::seconds(1));
			continue;
		}

		res = mysql_store_result(handle);
		if (res != nullptr)
		{
			break;
		}

		const auto error = mysql_errno(handle);
		if (error == 0)
		{
			databaseLock.unlock();
			return nullptr;
		}

		BlackTek::Console::Database::Error("[mysql_store_result] Query: {}\nMessage: {}", query.substr(0, 256), mysql_error(handle));
		if (not isRetryableError(error) or attempt + 1 >= MAX_RETRIES)
		{
			databaseLock.unlock();
			return nullptr;
		}
		std::this_thread::sleep_for(std::chrono::seconds(1));
	}
	databaseLock.unlock();

	if (res == nullptr)
	{
		return nullptr;
	}

	// retrieving results of query
	DBResult_ptr result = std::make_shared<DBResult>(res);
	if (!result->hasNext()) {
		return nullptr;
	}
	return result;
}

std::string Database::escapeBlob(const char* s, uint32_t length) const
{
	// the worst case is 2n + 1
	size_t maxLength = (static_cast<size_t>(length) * 2) + 1;

	std::string escaped;
	escaped.reserve(maxLength + 2);
	escaped.push_back('\'');

	if (length != 0) {
		thread_local std::vector<char> scratch;
		if (scratch.size() < maxLength) {
			scratch.resize(maxLength);
		}

		auto escaped_length = mysql_real_escape_string(handle, scratch.data(), s, length);
		escaped.append(scratch.data(), escaped_length);
	}

	escaped.push_back('\'');
	return escaped;
}

DBResult::DBResult(MYSQL_RES* res)
{
	handle = res;

	size_t i = 0;

	MYSQL_FIELD* field = mysql_fetch_field(handle);
	while (field) {
		listNames[field->name] = i++;
		field = mysql_fetch_field(handle);
	}

	row = mysql_fetch_row(handle);
}

DBResult::~DBResult()
{
	mysql_free_result(handle);
}

std::string_view DBResult::getString(std::string_view column) const
{
	auto it = listNames.find(column);
	if (it == listNames.end()) {
		std::cout << "[Error - DBResult::getString] Column '" << column << "' does not exist in result set."
			<< std::endl;
		return {};
	}

	if (row[it->second] == nullptr) {
		return {};
	}

	auto size = mysql_fetch_lengths(handle)[it->second];
	return { row[it->second], size };
}

bool DBResult::hasNext() const
{
	return row != nullptr;
}

bool DBResult::next()
{
	row = mysql_fetch_row(handle);
	return row != nullptr;
}

DBInsert::DBInsert(std::string query) : query(std::move(query))
{
	this->length = this->query.length();
}

bool DBInsert::addRow(const std::string& row)
{
	// adds new row to buffer
	const size_t rowLength = row.length();
	const size_t addedLength = rowLength + (values.empty() ? 2 : 3);
	if (not values.empty() and (length + addedLength) > Database::getInstance().getMaxPacketSize())
	{
		if (not execute())
		{
			return false;
		}
	}

	if (values.empty()) {
		values.reserve(rowLength + 2);
		values.push_back('(');
		values.append(row);
		values.push_back(')');
		length += rowLength + 2;
	} else {
		values.reserve(values.length() + rowLength + 3);
		values.push_back(',');
		values.push_back('(');
		values.append(row);
		values.push_back(')');
		length += rowLength + 3;
	}
	return true;
}

bool DBInsert::addRow(std::ostringstream& row)
{
	bool ret = addRow(row.str());
	row.str(std::string());
	return ret;
}

bool DBInsert::execute()
{
	if (values.empty()) {
		return true;
	}

	// executes buffer
	bool res = Database::getInstance().executeQuery(query + values);
	values.clear();
	length = query.length();
	return res;
}
