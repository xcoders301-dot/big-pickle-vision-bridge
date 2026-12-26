# Dukungan baca gambar dari user upload

Solusi agar agent bisa tetap "melihat" gambar yang dikirim user lewat chat pada model tanpa input gambar (harness hanya meneruskan teks `ERROR: Cannot read image (this model does not support image input)`).

## Cara kerja

Gambar yang di-upload user tidak hilang: OpenCode menyimpannya sebagai **base64** di database lokal:

- File: `/root/.local/share/opencode/opencode.db`
- Tabel: `session_message`
- Kolom: `data` (JSON) → `files[].data` (base64), `files[].mime` (`image/jpeg`, `image/png`, ...)
- Filter: `type='user'` dan `session_id = $OPENCODE_SESSION_ID`, urut `CAST(seq AS INTEGER)`

`probe-chatimg` (native ARM64, C, tanpa Python) membaca DB secara read-only lewat `dlopen("libsqlite3.so.0")`, mendekode base64, mendeteksi magic JPEG/PNG/WebP, menulis ke `/tmp/opencode/chat_img_seq<N>_<i>.jpg`, lalu mengeksekusi [`readimg`](https://github.com/xcoders301-dot/readimg) untuk dideskripsikan lewat vision model.

## Build

```sh
gcc -O2 -Wall -Wextra -o probe-chatimg probe_chatimg.c -ldl
install -m755 probe-chatimg /usr/local/bin/probe-chatimg
```

Hanya butuh `libc`, `libdl`, dan `libsqlite3.so.0` (di-`dlopen` saat runtime). Tidak ada Python, tidak ada dependensi header SQLite.

## Usage

```sh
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

## Integrasi ke konteks global

Tambahkan ke instruksi vision (`AGENTS.md` / `instructions/vision.md`) agar sesi baru otomatis memakai helper ini sebelum mengatakan tidak bisa melihat gambar:

> Bila gambar dikirim inline/base64 lewat chat dan muncul `ERROR: Cannot read image`, jangan langsung jawab tidak bisa melihat: jalankan `probe-chatimg ["prompt"]`. Base64 tersimpan di `session_message.data.files[].data` pada `/root/.local/share/opencode/opencode.db`.

## Catatan

- File gambar sementara ditulis di `/tmp/opencode/` (bukan artefak permanen).
- Tidak ada kredensial/token yang disimpan di repo ini; `readimg` membaca konfigurasi & API key dari `/root/opencode/vision/config` dan `groq.key`.
- `session_message.data.files[].data` berisi base64 mentah (tanpa prefix `data:image/...;base64,`); helper juga toleran terhadap whitespace dan karakter non-base64.
