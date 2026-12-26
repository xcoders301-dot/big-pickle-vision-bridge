# Dukungan baca gambar dari user upload

Gabungan dua helper native ARM64 (C, tanpa Python) untuk membaca gambar di STB Armbian:

| Binary | Fungsi |
|---|---|
| `readimg` | Vision helper: kirim file gambar lokal ke endpoint OpenAI-compatible (default Groq `qwen/qwen3.8-27b`) lalu cetak deskripsinya. |
| `probe-chatimg` | Ekstrak gambar base64 yang di-upload user lewat chat dari database OpenCode, tulis ke file, lalu otomatis memanggil `readimg`. |

`probe-chatimg` **bergantung pada `readimg`** (`execvp("readimg", ...)`), makanya kedua sumber kini berada di repo yang sama.

## Cara kerja `probe-chatimg`

Saat model tidak mendukung input gambar, harness hanya meneruskan teks `ERROR: Cannot read image (this model does not support image input)`. Gambarnya sendiri tetap tersimpan sebagai **base64** di database lokal:

- File: `/root/.local/share/opencode/opencode.db`
- Tabel: `session_message`
- Kolom: `data` (JSON) → `files[].data` (base64), `files[].mime` (`image/jpeg`, `image/png`, ...)
- Filter: `type='user'` dan `session_id = $OPENCODE_SESSION_ID`, urut `CAST(seq AS INTEGER)`

`probe-chatimg` membuka SQLite read-only lewat `dlopen("libsqlite3.so.0")`, mendekode base64, mendeteksi magic JPEG/PNG/WebP, menulis ke `/tmp/opencode/chat_img_seq<N>_<i>.jpg`, lalu menjalankan `readimg`.

## Build & install

Butuh `gcc`, `libc`, `libdl`, `libcurl.so.4`, dan `libsqlite3.so.0` (keduanya di-`dlopen` saat runtime; tidak perlu header SQLite/curl).

```sh
./build.sh
# atau manual:
gcc -O2 -Wall -Wextra -o readimg readimg.c -ldl
gcc -O2 -Wall -Wextra -o probe-chatimg probe_chatimg.c -ldl
install -m755 readimg probe-chatimg /usr/local/bin/
```

## Usage

```sh
# readimg (file lokal)
readimg /path/to/image.jpg ["prompt opsional"]

# probe-chatimg (gambar dari user upload di chat)
probe-chatimg                          # gambar terakhir di sesi ini -> decode + readimg
probe-chatimg "Deskripsikan detailnya" # dengan prompt khusus
probe-chatimg --all                    # semua gambar di sesi ini
probe-chatimg --no-read                # hanya ekstrak file, tanpa readimg
```

Output contoh:

```
seq=398 -> /tmp/opencode/chat_img_seq398_0.jpg
<deskripsi gambar dari readimg>
```

## Konfigurasi `readimg`

Config dibaca dari `-c` / `VISION_CONFIG` atau `./config` / `/root/opencode/vision/config`. Lihat `config.example` dan `README.txt`. Jangan commit API key (`*.key` di-ignore).

## Integrasi ke konteks global

Tambahkan ke instruksi vision (`AGENTS.md` / `instructions/vision.md`) agar sesi baru otomatis memakai helper ini sebelum mengatakan tidak bisa melihat gambar:

> Bila gambar dikirim inline/base64 lewat chat dan muncul `ERROR: Cannot read image`, jangan langsung jawab tidak bisa melihat: jalankan `probe-chatimg ["prompt"]`. Base64 tersimpan di `session_message.data.files[].data` pada `/root/.local/share/opencode/opencode.db`.

## Catatan

- File gambar sementara ditulis di `/tmp/opencode/` (bukan artefak permanen).
- Tidak ada kredensial/token yang disimpan di repo ini; `readimg` membaca konfigurasi & API key dari `/root/opencode/vision/config` dan `groq.key`.
- `session_message.data.files[].data` berisi base64 mentah (tanpa prefix `data:image/...;base64,`); helper juga toleran terhadap whitespace dan karakter non-base64.
- Repo lama `xcoders301-dot/readimg` kini digabung ke sini.
