#ifndef TELEGRAM_API_HPP
#define TELEGRAM_API_HPP

#include <Arduino.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <initializer_list>
#include <vector>
#define ARDUINOJSON_USE_LONG_LONG 1
#include <ArduinoJson.h>

#ifndef TELEGRAM_API_HOST
	#define TELEGRAM_API_HOST "api.telegram.org"
#endif

#ifndef TELEGRAM_API_PORT
	#define TELEGRAM_API_PORT 443
#endif

#ifndef TELEGRAM_UPDATES_LIMIT
	#if defined(ESP8266)
		#define TELEGRAM_UPDATES_LIMIT 2
	#else
		#define TELEGRAM_UPDATES_LIMIT 5
	#endif
#endif

#ifndef TELEGRAM_MAX_RESPONSE_SIZE
	#if defined(ESP8266)
		#define TELEGRAM_MAX_RESPONSE_SIZE 8192U
	#else
		#define TELEGRAM_MAX_RESPONSE_SIZE 32768U
	#endif
#endif

#ifndef TELEGRAM_REQUEST_TIMEOUT
	#define TELEGRAM_REQUEST_TIMEOUT 10000UL
#endif

#ifdef LOG_TELEGRAM_API
#undef LOG_TELEGRAM_API
#endif

#ifdef DEBUG
	#define LOG_TELEGRAM_API(func, ...) Serial.func(__VA_ARGS__)
#else
	#define LOG_TELEGRAM_API(func, ...) ;
#endif

struct TResult {
	int64_t chatId;
	int64_t messageId;
	int64_t threadId = 0; // ID топика супергруппы (0, если обычный чат или общий топик)
	String text;
	String from;
};

template <typename SSLTransport>
class TelegramAPI {

	public:

	// Конструктор
	TelegramAPI(SSLTransport& sslClient) : client(sslClient), apiHost(TELEGRAM_API_HOST)
	{}

	// установить токен, без него работать не будет (String)
	void setBotToken(const String& token) {
		_botToken = token;
	}
	// установить токен, без него работать не будет
	void setBotToken(const char* token) {
		_botToken = token ? String(token) : String();
	}

	// установить ID чата по умолчанию. Именно в него будут отправляться уведомления. Отвечать бот будет в тот чат, из которого пришел запрос
	void setChatID(int64_t chatID) {
		_chatId = chatID;
	}

	// период опроса в секундах. Каждая установка сбрасывает время отсчёта.
	void setInterval(int interval) {
		if (interval >= 1) updatePeriod = (uint32_t)interval * 1000UL; // не чаще, чем раз в секунду
		resetTimer();
	}

	// выставить задержку до следующего срабатывания, разово, в секундах
	void setNext(uint32_t next = 0) {
		nextUpdate = millis() + (next ? next * 1000UL : updatePeriod);
	}

	// Настройка интерактивного окна: временное ускорение опроса при активности
	// window - длительность окна в секундах после взаимодействия (0 - выключено)
	// fastInterval - ускоренный интервал опроса в секундах (по умолчанию 1 сек)
	void setInteractiveWindow(uint32_t window, uint32_t fastInterval = 1) {
		interactiveWindowDuration = window * 1000UL;
		interactivePeriod = (fastInterval >= 1 ? fastInterval : 1) * 1000UL;
		if (interactiveWindowDuration == 0) {
			interactiveWindowEnd = 0;
			resetTimer();
		}
	}

	// Активация или продление окна интерактивного (ускоренного) опроса
	void triggerInteractive() {
		if (interactiveWindowDuration > 0) {
			interactiveWindowEnd = millis() + interactiveWindowDuration;
			uint32_t nextFast = millis() + interactivePeriod;
			if ((int32_t)(nextUpdate - nextFast) > 0) {
				nextUpdate = nextFast;
			}
		}
	}

	// подключение обработчика сообщений
	void attachCallback(String (*handler)(TResult& tr)) {
		_callback = handler;
	}

	// отключение обработчика сообщений
	void detachCallback() {
		_callback = nullptr;
	}

	// подключение функции проверки состояния соединения
	void attachCheckConnection(bool (*handler)()) {
		_checkConnection = handler;
	}

	// отключение функции проверки состояния соединения
	void detachCheckConnection() {
		_checkConnection = nullptr;
	}

	// пропустить накопившиеся непрочитанные сообщения при следующем вызове checkMessage()
	void skipUpdates() {
		_skipPending = true;
	}

	// Отправка сообщения в указанный напрямую чат (с опциональным threadId топика)
	bool sendMessage(int64_t chatId, const char* message, int64_t threadId = 0) {
		if (!chatId || !message) return false; // не указан ID чата или текст сообщения
		if (_checkConnection && !_checkConnection()) return false; // канал связи недоступен

		JsonDocument doc;
		doc[F("chat_id")] = chatId;
		if (threadId > 0) {
			doc[F("message_thread_id")] = threadId;
		}

		const char* menuTag = "[MENU]";
		const char* menuPos = strstr(message, menuTag);
		if (menuPos) { // строка с меню
			size_t textLen = (size_t)(menuPos - message);
			doc[F("text")] = JsonString(message, textLen);
			const char* htmlEnd = strstr_P(message, PSTR("</"));
			if (htmlEnd && htmlEnd < menuPos) doc[F("parse_mode")] = F("HTML");

			JsonObject reply_markup = doc[F("reply_markup")].to<JsonObject>();
			const char* p = menuPos + 6; // пропустить "[MENU]"
			if (*p) {
				reply_markup[F("resize_keyboard")] = true;
				reply_markup[F("persistent")] = true;
				JsonArray keyboard = reply_markup[F("keyboard")].to<JsonArray>();
				JsonArray currentRow;

				while (*p) {
					const char* delim = strpbrk(p, "\n\t");
					size_t btnLen = delim ? (size_t)(delim - p) : strlen(p);
					if (btnLen > 0) {
						if (currentRow.isNull()) {
							currentRow = keyboard.add<JsonArray>();
						}
						currentRow.add<JsonObject>()[F("text")] = JsonString(p, btnLen);
					}
					if (!delim) break;
					if (*delim == '\n') {
						currentRow = JsonArray(); // переход на новую строку при следующей непустой кнопке
					}
					p = delim + 1;
				}
				if (keyboard.size() == 0) {
					reply_markup.clear();
					reply_markup[F("remove_keyboard")] = true;
				}
			} else { // пустое меню — убрать клавиатуру
				reply_markup[F("remove_keyboard")] = true;
			}
		} else { // обычное сообщение без меню
			doc[F("text")] = message;
			if (strstr_P(message, PSTR("</"))) doc[F("parse_mode")] = F("HTML");
		}

		String jsonPayload;
		serializeJson(doc, jsonPayload);
		LOG_TELEGRAM_API(println, jsonPayload);

		ApiResult r = apiRequest(F("sendMessage"), jsonPayload);
		if (r.result) {
			_lastMessageId = r.json[F("result")][F("message_id")] | (int64_t)0;
			triggerInteractive();
		}
		return r.result;
	}
	// Отправка сообщения в указанный напрямую чат (String, с опциональным threadId)
	bool sendMessage(int64_t chatId, const String& message, int64_t threadId = 0) {
		return sendMessage(chatId, message.c_str(), threadId);
	}
	// Отправка сообщения в указанный setChatID чат (с опциональным threadId)
	bool sendMessage(const char* message, int64_t threadId = 0) {
		return _chatId != 0 ? sendMessage(_chatId, message, threadId) : false;
	}
	// Отправка сообщения в указанный setChatID чат (String, с опциональным threadId)
	bool sendMessage(const String& message, int64_t threadId = 0) {
		return _chatId != 0 ? sendMessage(_chatId, message.c_str(), threadId) : false;
	}

	// Редактирование текста ранее отправленного сообщения в указанном чате
	bool editMessage(int64_t chatId, int64_t messageId, const char* message) {
		if (!chatId || !messageId || !message) return false;
		if (_checkConnection && !_checkConnection()) return false;

		JsonDocument doc;
		doc[F("chat_id")] = chatId;
		doc[F("message_id")] = messageId;
		doc[F("text")] = message;
		if (strstr_P(message, PSTR("</"))) doc[F("parse_mode")] = F("HTML");

		String jsonPayload;
		serializeJson(doc, jsonPayload);
		LOG_TELEGRAM_API(println, jsonPayload);

		ApiResult r = apiRequest(F("editMessageText"), jsonPayload);
		return r.result;
	}
	// Редактирование текста сообщения в указанном чате (String)
	bool editMessage(int64_t chatId, int64_t messageId, const String& message) {
		return editMessage(chatId, messageId, message.c_str());
	}
	// Редактирование текста сообщения в чате по умолчанию (setChatID)
	bool editMessage(int64_t messageId, const char* message) {
		return _chatId != 0 ? editMessage(_chatId, messageId, message) : false;
	}
	// Редактирование текста сообщения в чате по умолчанию (setChatID, String)
	bool editMessage(int64_t messageId, const String& message) {
		return _chatId != 0 ? editMessage(_chatId, messageId, message.c_str()) : false;
	}

	// Получение ID последнего отправленного сообщения
	int64_t getLastMessageId() const {
		return _lastMessageId;
	}

	// Удаление сообщений с указанными ID из указанного чата. Список ID в формате: {20,21,22}
	bool deleteMessages(int64_t chatId, std::initializer_list<int64_t> messageIDs) {
		if (!chatId || messageIDs.size() == 0) return false;
		if (_checkConnection && !_checkConnection()) return false;

		JsonDocument doc;
		doc[F("chat_id")] = chatId;
		JsonArray message_ids = doc[F("message_ids")].to<JsonArray>();
		for (auto id : messageIDs) {
			message_ids.add(id);
		}

		String jsonPayload;
		serializeJson(doc, jsonPayload);
		LOG_TELEGRAM_API(println, jsonPayload);

		ApiResult r = apiRequest(F("deleteMessages"), jsonPayload);
		return r.result;
	}
	// Удаление сообщений с указанными ID из указанного чата по умолчанию. Список ID в формате: {20,21,22}
	bool deleteMessages(std::initializer_list<int64_t> messageIDs) {
		return _chatId != 0 ? deleteMessages(_chatId, messageIDs) : false;
	}
	// Удаление нескольких сообщений из указанного чата (вектор ID)
	bool deleteMessages(int64_t chatId, const std::vector<int64_t>& messageIDs) {
		if (!chatId || messageIDs.empty()) return false;
		if (_checkConnection && !_checkConnection()) return false;

		JsonDocument doc;
		doc[F("chat_id")] = chatId;
		JsonArray message_ids = doc[F("message_ids")].to<JsonArray>();
		for (auto id : messageIDs) {
			message_ids.add(id);
		}

		String jsonPayload;
		serializeJson(doc, jsonPayload);
		LOG_TELEGRAM_API(println, jsonPayload);

		ApiResult r = apiRequest(F("deleteMessages"), jsonPayload);
		return r.result;
	}
	// Удаление нескольких сообщений из чата по умолчанию (вектор ID)
	bool deleteMessages(const std::vector<int64_t>& messageIDs) {
		return _chatId != 0 ? deleteMessages(_chatId, messageIDs) : false;
	}

	// Удаление одного сообщения по его ID из чата с chatId
	bool deleteMessage(int64_t chatId, int64_t messageId) {
		if (!chatId || !messageId) return false;
		if (_checkConnection && !_checkConnection()) return false;

		JsonDocument doc;
		doc[F("chat_id")] = chatId;
		doc[F("message_id")] = messageId;

		String jsonPayload;
		serializeJson(doc, jsonPayload);
		LOG_TELEGRAM_API(println, jsonPayload);

		ApiResult r = apiRequest(F("deleteMessage"), jsonPayload);
		return r.result;
	}
	// Удаление одного сообщения по его ID из чата с chat_id по умолчанию
	bool deleteMessage(int64_t messageId) {
		return _chatId != 0 ? deleteMessage(_chatId, messageId) : false;
	}

	// Проверка новых сообщений. К этому моменту должна быть установлена функция для обработки сообщений attachCallback
	// возвращает число полученных сообщений, или <0 если ошибка
	int checkMessage(bool force = false) {
		int result = 0;

		if (!force && !isDue()) return 0; // время запроса ещё не пришло
		if (!_callback) return -2; // если callback функция не установлена, проверка не имеет смысла
		if (_checkConnection && !_checkConnection()) return -3; // канал связи недоступен

		JsonDocument doc;
		if (_skipPending) {
			doc[F("limit")] = 1;
			doc[F("offset")] = -1;
		} else {
			doc[F("limit")] = TELEGRAM_UPDATES_LIMIT;
			doc[F("offset")] = lastUpdateId + 1;
		}

		String jsonPayload;
		serializeJson(doc, jsonPayload);

		ApiResult ar = apiRequest(F("getUpdates"), jsonPayload);
		resetTimer();

		if (!ar.result) return -1;

		JsonArray all_msg = ar.json[F("result")];
		if (_skipPending) {
			for (JsonObject upd : all_msg) {
				int64_t uid = upd[F("update_id")].as<int64_t>();
				if (uid > lastUpdateId) lastUpdateId = uid;
			}
			_skipPending = false;
			return 0;
		}

		for (JsonObject upd : all_msg) {
			int64_t uid = upd[F("update_id")].as<int64_t>();
			if (uid <= lastUpdateId) continue;
			lastUpdateId = uid;

			if (upd[F("message")].is<JsonObject>()) {
				JsonObject msg = upd[F("message")];
				TResult r;
				r.chatId    = msg[F("chat")][F("id")].as<int64_t>();
				r.messageId = msg[F("message_id")].as<int64_t>();
				r.threadId  = msg[F("message_thread_id")] | (int64_t)0;
				r.text      = msg[F("text")]                  | "";
				r.from      = msg[F("from")][F("first_name")] | "";

				LOG_TELEGRAM_API(printf_P, PSTR("[MSG] %s (%lld): %s\n"), r.from.c_str(), r.chatId, r.text.c_str());
				if (_callback) {
					if (strict) {
						bool allowed = (_chatId != 0 && r.chatId == _chatId);
						if (!allowed && whiteList.length() > 0) allowed = isWhitelisted(r.chatId, whiteList);
						if (!allowed) continue; // сообщение от неавторизованного чата игнорируется
					}
					triggerInteractive();
					delayMs(1);
					String toSend = _callback(r);
					if (toSend.length() > 0) {
						delayMs(1); // небольшая задержка между приёмом и отправкой сообщения для сброса watchdog
						sendMessage(r.chatId, toSend.c_str(), r.threadId);
					}
				}
				result++;
			}
		}
		return result;
	}

	// Проверка, есть ли чат в переданном списке разрешенных
	static bool isWhitelisted(const int64_t& chatId, const String& list) {
		if (!chatId || list.length() == 0) return false;
		int pos1 = 0;
		while (pos1 < (int)list.length()) {
			int pos2 = list.indexOf(',', pos1);
			String tmp = (pos2 >= 0) ? list.substring(pos1, pos2) : list.substring(pos1);
			tmp.trim();
			if (atoll(tmp.c_str()) == chatId) return true;
			if (pos2 < 0) break;
			pos1 = pos2 + 1;
		}
		return false;
	}

	// Проверка, есть ли чат в свойстве whiteList
	bool isWhitelisted(const int64_t& chatId) const {
		return isWhitelisted(chatId, whiteList);
	}

	// Извлечение первого номера из переданного списка чатов
	static int64_t extractFirstNumber(const String& list) {
		String trimmed = list;
		trimmed.trim();
		return atoll(trimmed.c_str());
	}

	// Извлечение первого номера из свойства whiteList
	int64_t extractFirstNumber() const {
		return extractFirstNumber(whiteList);
	}

	// Отослать сообщения всем, кто в переданном списке (const char*, с опциональным threadId)
	// Не прерывает рассылку при ошибке одного получателя; возвращает true, если отправлено хотя бы одно и все успешно
	bool sendMessageToAll(const String& list, const char* message, int64_t threadId = 0) {
		if (!message || list.length() == 0) return false;
		bool anyAttempted = false;
		bool allSucceeded = true;
		int pos1 = 0;
		while (pos1 < (int)list.length()) {
			int pos2 = list.indexOf(',', pos1);
			String tmp = (pos2 >= 0) ? list.substring(pos1, pos2) : list.substring(pos1);
			tmp.trim();
			int64_t id = atoll(tmp.c_str());
			if (id != 0) {
				anyAttempted = true;
				if (!sendMessage(id, message, threadId)) {
					allSucceeded = false;
				}
			}
			if (pos2 < 0) break;
			pos1 = pos2 + 1;
		}
		return anyAttempted && allSucceeded;
	}

	// Отослать сообщения всем, кто в переданном списке (String, с опциональным threadId)
	bool sendMessageToAll(const String& list, const String& message, int64_t threadId = 0) {
		return sendMessageToAll(list, message.c_str(), threadId);
	}

	// Отослать сообщения всем, кто в свойстве whiteList (const char*, с опциональным threadId)
	bool sendMessageToAll(const char* message, int64_t threadId = 0) {
		return sendMessageToAll(whiteList, message, threadId);
	}

	// Отослать сообщения всем, кто в свойстве whiteList (String, с опциональным threadId)
	bool sendMessageToAll(const String& message, int64_t threadId = 0) {
		return sendMessageToAll(whiteList, message.c_str(), threadId);
	}

	// Проверка команды независимо от наличия "/" в начале. Регистр имеет значение.
	// Поддерживает аргументы ("/cmd arg") и упоминание бота в группах ("/cmd@BotName").
	bool is_command(const String& in, const String& command) const {
		if (command.length() == 0 || in.length() == 0) return false;
		size_t inOffset = (in[0] == '/') ? 1 : 0;
		size_t cmdOffset = (command[0] == '/') ? 1 : 0;
		size_t cmdLen = command.length() - cmdOffset;
		if (cmdLen == 0 || in.length() < inOffset + cmdLen) return false;
		if (strncmp(in.c_str() + inOffset, command.c_str() + cmdOffset, cmdLen) != 0) return false;
		char next = in.c_str()[inOffset + cmdLen];
		return next == '\0' || next == ' ' || next == '@' || next == '\t' || next == '\r' || next == '\n';
	}

	// Принимать сообщения только от чата указанного в _chatId или номеров из whiteList
	bool strict = false;
	// Список разрешенных chat_id (через запятую)
	String whiteList;

	private:

	struct ApiResult {
		bool result;
		JsonDocument json;
	};

	static void delayMs(uint32_t ms) {
		if (ms == 0) {
			yield();
			return;
		}
		#ifdef INC_FREERTOS_H
		TickType_t ticks = pdMS_TO_TICKS(ms);
		vTaskDelay(ticks > 0 ? ticks : 1);
		#else
		delay(ms);
		#endif
	}

	static bool startsWithIgnoreCase(const char* str, const char* prefix) {
		while (*prefix) {
			if (!*str) return false;
			if (tolower((unsigned char)*str) != tolower((unsigned char)*prefix)) return false;
			str++;
			prefix++;
		}
		return true;
	}

	static bool containsIgnoreCase(const char* haystack, const char* needle) {
		if (!*needle) return true;
		for (; *haystack; haystack++) {
			if (startsWithIgnoreCase(haystack, needle)) return true;
		}
		return false;
	}

	// Чтение одной строки HTTP-заголовка/размера чанка (без завершающих \r\n) с учётом общего таймаута и WDT
	bool readHeaderLine(String& line, uint32_t startMs, uint32_t timeoutMs) {
		line = "";
		const size_t maxLineLen = 512;
		while (true) {
			if (client.available() > 0) {
				int c = client.read();
				if (c < 0) continue;
				if (c == '\n') {
					if (line.length() > 0 && line[line.length() - 1] == '\r') {
						line.remove(line.length() - 1);
					}
					return true;
				}
				if (line.length() < maxLineLen) {
					line += (char)c;
				}
			} else if (!client.connected()) {
				if (line.length() > 0 && line[line.length() - 1] == '\r') {
					line.remove(line.length() - 1);
				}
				return line.length() > 0;
			} else if (millis() - startMs >= timeoutMs) {
				return false;
			} else {
				delayMs(1);
			}
		}
	}

	// Чтение ровно targetLen байт тела ответа в response с учётом таймаута, WDT и состояния соединения
	bool readExactBytes(String& out, size_t targetLen, uint32_t startMs, uint32_t timeoutMs) {
		uint8_t buf[128];
		size_t received = 0;
		while (received < targetLen) {
			int avail = client.available();
			if (avail > 0) {
				size_t remaining = targetLen - received;
				size_t toRead = remaining < sizeof(buf) ? remaining : sizeof(buf);
				if ((size_t)avail < toRead) toRead = (size_t)avail;
				int n = client.read(buf, toRead);
				if (n > 0) {
					for (int i = 0; i < n; i++) {
						out += (char)buf[i];
					}
					received += (size_t)n;
				}
			} else if (!client.connected()) {
				return false;
			} else if (millis() - startMs >= timeoutMs) {
				return false;
			} else {
				delayMs(1);
			}
		}
		return true;
	}

	// запрос к API telegram. Всегда POST, в payload должна быть сформированная строка Json
	// в type должна быть вызываемая функция: sendMessage, getUpdates...
	ApiResult apiRequest(const String& type, const String& payload) {
		JsonDocument responseDoc;

		if (_botToken.length() < 38) return {false, responseDoc}; // нет токена — нет запроса

		for (int attempt = 1; attempt <= maxRetries; attempt++) {
			int statusCode = -1;
			int contentLength = -1;
			bool isChunked = false;
			String response;
			responseDoc.clear();

			if (!checkConnection()) { // попытка соединиться с сервером, если нет — повтор
				LOG_TELEGRAM_API(printf_P, PSTR("Connection failed, attempt %d/%d\n"), attempt, maxRetries);
				if (attempt < maxRetries) delayMs(retryDelay);
				continue;
			}

			// Потоковая отправка заголовков и тела без дублирования payload в RAM
			bool writeOk = true;
			writeOk = writeOk && (client.print(F("POST /bot")) > 0);
			writeOk = writeOk && (client.print(_botToken) > 0);
			writeOk = writeOk && (client.print('/') > 0);
			writeOk = writeOk && (client.print(type) > 0);
			writeOk = writeOk && (client.print(F(" HTTP/1.1\r\nHost: ")) > 0);
			writeOk = writeOk && (client.print(apiHost) > 0);
			writeOk = writeOk && (client.print(F("\r\nContent-Type: application/json\r\nContent-Length: ")) > 0);
			writeOk = writeOk && (client.print(payload.length()) > 0);
			writeOk = writeOk && (client.print(F("\r\nConnection: close\r\n\r\n")) > 0);
			if (writeOk && payload.length() > 0) {
				writeOk = (client.write((const uint8_t*)payload.c_str(), payload.length()) == payload.length());
			}
			if (!writeOk) {
				LOG_TELEGRAM_API(println, F("Write error"));
				client.stop();
				if (attempt < maxRetries) delayMs(retryDelay);
				continue;
			}

			const uint32_t reqTimeoutMs = TELEGRAM_REQUEST_TIMEOUT;
			uint32_t startMs = millis();

			// Ожидание начала ответа от сервера (защита от переполнения millis())
			while (client.connected() && !client.available() && (millis() - startMs < reqTimeoutMs)) {
				delayMs(10);
			}

			// Чтение статусной строки и HTTP-заголовков
			bool headersOk = false;
			String headerLine;
			while (readHeaderLine(headerLine, startMs, reqTimeoutMs)) {
				if (headerLine.length() == 0) {
					headersOk = (statusCode > 0);
					break;
				}
				if (statusCode < 0 && startsWithIgnoreCase(headerLine.c_str(), "HTTP/1.")) {
					statusCode = getHttpStatusCode(headerLine);
				} else if (startsWithIgnoreCase(headerLine.c_str(), "Content-Length:")) {
					const char* val = headerLine.c_str() + 15;
					while (*val == ' ' || *val == '\t') val++;
					contentLength = atoi(val);
				} else if (startsWithIgnoreCase(headerLine.c_str(), "Transfer-Encoding:")) {
					if (containsIgnoreCase(headerLine.c_str() + 18, "chunked")) {
						isChunked = true;
					}
				}
			}

			if (!headersOk) {
				LOG_TELEGRAM_API(println, F("Network error (headers)"));
				client.stop();
				if (attempt < maxRetries) delayMs(retryDelay);
				continue;
			}

			// Чтение тела ответа
			bool bodyOk = true;
			if (contentLength > 0) {
				if ((size_t)contentLength > TELEGRAM_MAX_RESPONSE_SIZE) {
					LOG_TELEGRAM_API(printf_P, PSTR("Response too large: %d\n"), contentLength);
					client.stop();
					return {false, responseDoc};
				}
				response.reserve((size_t)contentLength);
				bodyOk = readExactBytes(response, (size_t)contentLength, startMs, reqTimeoutMs);
			} else if (isChunked) {
				String chunkLine;
				while (true) {
					if (!readHeaderLine(chunkLine, startMs, reqTimeoutMs)) {
						bodyOk = false;
						break;
					}
					if (chunkLine.length() == 0) continue;
					unsigned long chunkSize = strtoul(chunkLine.c_str(), nullptr, 16);
					if (chunkSize == 0) break;
					if (response.length() + chunkSize > TELEGRAM_MAX_RESPONSE_SIZE) {
						LOG_TELEGRAM_API(println, F("Chunked response too large"));
						client.stop();
						return {false, responseDoc};
					}
					response.reserve(response.length() + (size_t)chunkSize);
					if (!readExactBytes(response, (size_t)chunkSize, startMs, reqTimeoutMs)) {
						bodyOk = false;
						break;
					}
					// Пропуск завершающего \r\n после тела чанка
					if (!readHeaderLine(chunkLine, startMs, reqTimeoutMs)) {
						bodyOk = false;
						break;
					}
				}
			} else if (contentLength < 0) {
				// Fallback для HTTP/1.0 или ответа без Content-Length при Connection: close
				uint8_t buf[128];
				while (client.connected() || client.available() > 0) {
					int avail = client.available();
					if (avail > 0) {
						size_t toRead = (size_t)avail < sizeof(buf) ? (size_t)avail : sizeof(buf);
						int n = client.read(buf, toRead);
						if (n > 0) {
							if (response.length() + (size_t)n > TELEGRAM_MAX_RESPONSE_SIZE) {
								LOG_TELEGRAM_API(println, F("Response too large"));
								client.stop();
								return {false, responseDoc};
							}
							for (int i = 0; i < n; i++) {
								response += (char)buf[i];
							}
						}
					} else if (millis() - startMs >= reqTimeoutMs) {
						bodyOk = false;
						break;
					} else {
						delayMs(1);
					}
				}
			}

			client.stop();

			if (!bodyOk) {
				LOG_TELEGRAM_API(println, F("Network error (body timeout/incomplete)"));
				if (attempt < maxRetries) delayMs(retryDelay);
				continue;
			}

			LOG_TELEGRAM_API(printf_P, PSTR("status code: %d\nanswer\n"), statusCode);
			LOG_TELEGRAM_API(println, response);

			DeserializationError error = deserializeJson(responseDoc, response.c_str());

			if (statusCode == 429) {
				int retryAfter = (!error) ? (responseDoc[F("parameters")][F("retry_after")] | 60) : 60;
				if (retryAfter < 1) retryAfter = 1;
				LOG_TELEGRAM_API(printf_P, PSTR("Rate limit exceeded, retry after %d seconds\n"), retryAfter);
				if (attempt < maxRetries) {
					delayMs((uint32_t)retryAfter * 1000UL);
				}
				continue;
			}

			if (statusCode >= 400 && statusCode < 500) {
				#ifdef DEBUG
				int errorCode = (!error) ? (responseDoc[F("error_code")] | statusCode) : statusCode;
				String description = (!error) ? (responseDoc[F("description")] | String(F("Client error"))) : String(F("Client error"));
				LOG_TELEGRAM_API(printf_P, PSTR("Telegram HTTP/API error %d: %s\n"), errorCode, description.c_str());
				#endif
				// Постоянные ошибки клиента (400, 401, 403, 404, 409 и т.д.) бессмысленно повторять
				return {false, responseDoc};
			}

			if (statusCode != 200) {
				LOG_TELEGRAM_API(printf_P, PSTR("HTTP error: %d\n"), statusCode);
				if (attempt < maxRetries) delayMs(retryDelay);
				continue;
			}

			if (error) {
				LOG_TELEGRAM_API(printf_P, PSTR("deserializeJson() failed: %s\n"), error.c_str());
				if (attempt < maxRetries) delayMs(retryDelay);
				continue;
			}

			if (!responseDoc[F("ok")].as<bool>()) {
				int errorCode = responseDoc[F("error_code")] | 0;
				#ifdef DEBUG
				String description = responseDoc[F("description")] | String(F("Unknown error"));
				LOG_TELEGRAM_API(printf_P, PSTR("Telegram API error %d: %s\n"), errorCode, description.c_str());
				#endif
				if (errorCode >= 400 && errorCode < 500 && errorCode != 429) {
					return {false, responseDoc};
				}
				if (attempt < maxRetries) delayMs(retryDelay);
				continue;
			}

			return {true, responseDoc};
		}
		// Все попытки завершились неудачей
		return {false, responseDoc};
	}

	// Проверка соединения
	bool checkConnection() {
		if (!client.connect(apiHost, apiPort)) {
			LOG_TELEGRAM_API(println, F("No connection to Telegram server"));
			client.stop();
			return false;
		}
		return true;
	}

	// Чтение HTTP-кода из ответа (поддерживает HTTP/1.0 и HTTP/1.1)
	int getHttpStatusCode(const String& response) {
		if (response.length() >= 12 && startsWithIgnoreCase(response.c_str(), "HTTP/1.") && response[8] == ' ') {
			int code = response.substring(9, 12).toInt();
			return code > 0 ? code : -1;
		}
		return -1;
	}

	// Проверка наступления времени опроса без сброса таймера
	bool isDue() const {
		return (int32_t)(millis() - nextUpdate) >= 0;
	}

	// сброс таймера на установленный интервал (с учётом интерактивного окна)
	void resetTimer() {
		uint32_t period = updatePeriod;
		if (interactiveWindowDuration > 0 && (int32_t)(interactiveWindowEnd - millis()) > 0) {
			period = interactivePeriod;
		}
		nextUpdate = millis() + period;
	}

	SSLTransport& client;    // Ссылка на SSLClient

	String _botToken;
	const int maxRetries = 3; // Максимум попыток при ошибке соединения
	const uint32_t retryDelay = 1000; // Задержка между попытками (мс)

	int64_t lastUpdateId = 0, _chatId = 0, _lastMessageId = 0;
	uint32_t nextUpdate = 0;
	uint32_t updatePeriod = 10000;
	uint32_t interactivePeriod = 1000;
	uint32_t interactiveWindowDuration = 0;
	uint32_t interactiveWindowEnd = 0;
	bool _skipPending = false;

	const char* apiHost;
	const uint16_t apiPort = TELEGRAM_API_PORT;

	String (*_callback)(TResult& tr) = nullptr;
	bool (*_checkConnection)() = nullptr;

};

#undef LOG_TELEGRAM_API
#endif
