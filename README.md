# Asynchronous HTTP/HTTPS Forward Proxy

Это простой асинхронный proxy-сервер на C++20.

Он принимает запросы от браузера или `curl`, подключается к нужному сайту и
передает данные между клиентом и этим сайтом.

Проект поддерживает:

- обычные HTTP-запросы;
- HTTPS-сайты через метод `CONNECT`;
- несколько одновременных подключений;
- таймауты, логи и обработку сетевых ошибок;
- сборку через CMake;
- запуск через Docker.

Сервер не расшифровывает HTTPS-трафик. Для HTTPS он просто создает
туннель между клиентом и сайтом. Сертификаты не подменяются, содержимое HTTPS
запросов proxy не видит.

## Как работает

Для HTTP proxy получает запрос, например на `http://example.com`, сам
подключается к `example.com`, отправляет туда запрос и возвращает ответ клиенту.

Для HTTPS браузер сначала отправляет proxy команду:

```text
CONNECT example.com:443
```

После этого proxy открывает TCP-соединение с `example.com:443` и начинает просто
передавать байты в обе стороны. Сам TLS-сеанс остается между браузером и сайтом.

## Что лежит в проекте

```text
.
├── CMakeLists.txt          # настройки сборки CMake
├── Dockerfile              # сборка Docker-образа
├── docker-compose.yml      # запуск через Docker Compose
├── include/proxy/          # заголовочные файлы
├── src/                    # основной C++ код
└── tests/                  # тесты
```

Главная логика proxy находится в `src/proxy_server.cpp`.

## Что нужно для сборки

Нужны:

- CMake 3.20 или новее;
- компилятор с поддержкой C++20;
- Boost 1.74 или новее;
- желательно Ninja, если путь к проекту содержит двоеточие `:`.


## Сборка

Из папки проекта:

```bash
cmake -S . -B build-ninja -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-ninja
```


## Запуск

```bash
./build-ninja/async-forward-proxy --listen-address 127.0.0.1 --port 8080 --threads 4
```

После запуска proxy будет слушать адрес:

```text
127.0.0.1:8080
```

## Проверка

Проверить HTTP:

```bash
curl -x http://127.0.0.1:8080 http://example.com/
```

Проверить HTTPS:

```bash
curl -x http://127.0.0.1:8080 https://example.com/
```

Если оба запроса возвращают HTML-страницу, proxy работает.

## Запуск через Docker

```bash
docker compose up --build
```

Или вручную:

```bash
docker build -t async-forward-proxy .
docker run --rm -p 127.0.0.1:8080:8080 async-forward-proxy
```


## Параметры запуска

| Аргумент | Что делает | По умолчанию |
|---|---|---:|
| `--listen-address` | адрес, на котором слушает proxy | `0.0.0.0` |
| `--port` | порт proxy-сервера | `8080` |
| `--threads` | количество рабочих потоков | число CPU |
| `--timeout` | таймаут сетевых операций | `30` секунд |
| `--max-body-mb` | максимальный размер HTTP-тела | `64` MiB |

Эти же настройки можно передать через переменные окружения:

```text
PROXY_LISTEN_ADDRESS
PROXY_PORT
PROXY_THREADS
PROXY_TIMEOUT_SECONDS
PROXY_MAX_BODY_MB
```

Аргументы командной строки имеют приоритет над переменными окружения.

