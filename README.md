# Asynchronous HTTP/HTTPS Forward Proxy

Асинхронный forward proxy на C++20. Обычные HTTP-запросы проксируются на
целевой сервер через Boost.Beast, а HTTPS-соединения передаются как прозрачный
двунаправленный TCP-туннель после метода `CONNECT`. TLS при этом остаётся между
клиентом и целевым сервером: proxy не расшифровывает и не подменяет сертификаты.

## Возможности

- HTTP/1.0 и HTTP/1.1, включая тела GET/POST/PUT и повторное использование
  клиентского соединения;
- HTTPS и другие TCP-протоколы через `CONNECT host:port`;
- полностью асинхронные DNS, accept, connect, read и write операции;
- многопоточный `io_context` со strand на каждое клиентское соединение;
- таймауты DNS, подключения, HTTP I/O и неактивных туннелей;
- фильтрация hop-by-hop заголовков, корректный `Host` и добавление `Via`;
- ограничение размера буферизуемого HTTP-тела и потоковая передача туннелей;
- структурированные логи соединений и корректная остановка по SIGINT/SIGTERM;
- multi-stage Docker image, непривилегированный пользователь и read-only runtime.

## Сборка

Требуются CMake 3.20+, компилятор с C++20 и Boost 1.74+.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Если полный путь к проекту содержит двоеточие (`:`), генератор Unix Makefiles
не сможет создать корректные dependency rules. В таком каталоге используйте
Ninja (`cmake -G Ninja ...`) либо откройте исходники через путь/символическую
ссылку без двоеточия.

## Запуск

```bash
./build/async-forward-proxy --listen-address 127.0.0.1 --port 8080 --threads 4
```

Проверка HTTP и HTTPS:

```bash
curl -x http://127.0.0.1:8080 http://example.com/
curl -x http://127.0.0.1:8080 https://example.com/
```

Параметры:

| Аргумент | Переменная окружения | Значение по умолчанию |
|---|---|---:|
| `--listen-address` | `PROXY_LISTEN_ADDRESS` | `0.0.0.0` |
| `--port` | `PROXY_PORT` | `8080` |
| `--threads` | `PROXY_THREADS` | число CPU |
| `--timeout` | `PROXY_TIMEOUT_SECONDS` | `30` секунд |
| `--max-body-mb` | `PROXY_MAX_BODY_MB` | `64` MiB |

Аргументы командной строки имеют приоритет над переменными окружения.

## Docker

```bash
docker build -t async-forward-proxy .
docker run --rm -p 127.0.0.1:8080:8080 async-forward-proxy
```

Или `docker compose up --build`. В compose порт намеренно публикуется только на
localhost.

## Архитектура и ограничения

Каждый HTTP message сейчас целиком буферизуется до лимита `--max-body-mb`.
CONNECT-трафик передаётся потоково блоками по 32 KiB и ограничен только
таймаутом неактивности. Для каждого HTTP-запроса создаётся отдельное соединение
с целевым сервером; клиентское keep-alive соединение при этом поддерживается.

Это минимальный proxy без аутентификации и ACL. Не публикуйте его напрямую в
интернет: открытые proxy быстро используются для нежелательного трафика. Для
production-развёртывания добавьте allowlist назначения/клиентов, аутентификацию,
лимиты числа соединений и метрики.

