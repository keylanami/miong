# Setup Firebase untuk Miong

Alat (ESP32-S3) dan app Android bertukar data lewat Firebase Realtime Database. Alat tetap memutuskan
sendiri kapan memberi makan, jadi kalau internet mati jadwal dan sensor kucing tetap jalan. Firebase
hanya untuk memantau, mengubah pengaturan, dan feed dari jauh.

Yang harus kamu kerjakan sendiri adalah langkah 1-6 di console Firebase (butuh akun Google-mu).

## 1. Buat proyek
1. Buka https://console.firebase.google.com, **Create a project**, nama bebas (mis. `miong`).
2. Google Analytics boleh dimatikan.

## 2. Realtime Database
1. Menu **Build > Realtime Database > Create Database**.
2. Lokasi: **Singapore (asia-southeast1)**. Mode: **Locked mode** (rules diganti di langkah 3).
3. Salin URL database di bagian atas halaman, bentuknya `https://NAMA-default-rtdb.asia-southeast1.firebasedatabase.app`.
   Ini nilai `FB_DB_URL` di firmware (tanpa `/` di akhir).

## 3. Pasang rules
Tab **Rules**, hapus isinya, tempel seluruh isi `database.rules.json`, lalu **Publish**.
Rules ini: hanya akun yang login (anonim pun boleh) yang bisa membaca/menulis, dan nilai pengaturan dibatasi
rentang aman (porsi 5-60 g, kuota 1-20, dst).

## 4. Aktifkan login anonim
**Build > Authentication > Get started > Sign-in method > Anonymous > Enable**.
App dan alat masuk otomatis tanpa layar login.

## 5. Web API Key (untuk alat)
**Project settings (ikon roda gigi) > General > Web API Key**. Ini nilai `FB_API_KEY` di firmware.

## 6. Daftarkan app Android
1. Project settings > General > **Add app > Android**.
2. Package name: `com.miong.feeder`. Lainnya boleh dikosongkan.
3. Unduh **google-services.json** dan taruh di folder `app/` project ini (sejajar `app/build.gradle.kts`).

## 7. Firmware
1. Di `miong_s3_i2s.ino`: ubah `#define USE_CLOUD 0` menjadi `1`.
2. Isi `WIFI_SSID`, `WIFI_PASS`, `FB_API_KEY`, `FB_DB_URL`.
3. Tidak ada library tambahan: yang dipakai hanya `HTTPClient` dan `WiFiClientSecure` bawaan ESP32 core.
4. Upload. Di Serial Monitor (115200) harus muncul `Cloud uid: ...`. Setelah itu LCD punya halaman "Cloud: terhubung".
5. Di console, tab **Data** harus terisi `miong/status` (tiap ±10 detik) dan `miong/config` (nilai awal dari alat).

Kalau gagal, Serial Monitor mencetak kode HTTP-nya:

| Pesan | Artinya |
|---|---|
| `Cloud login gagal: HTTP 400 ... API_KEY_INVALID` | `FB_API_KEY` salah |
| `Cloud login gagal: HTTP 400 ... OPERATION_NOT_ALLOWED` | Anonymous belum di-enable (langkah 4) |
| `... -> HTTP 401` atau `403` | Rules belum dipasang atau menolak (langkah 3) |
| `... -> HTTP 404` | `FB_DB_URL` salah atau database belum dibuat |
| `HTTP -1` | WiFi tidak ada internet atau TLS gagal |

## 8. App
1. Buka folder `miong-app` di **Android Studio**, tunggu Gradle sync. Kalau Studio menawarkan update
   Android Gradle Plugin atau Kotlin, terima saja.
2. Jalankan di HP (aktifkan USB debugging) atau emulator.
3. Tab **Status** menampilkan berat, state, kuota, dan tombol feed. **Jadwal** untuk jam makan dan porsi.
   **Riwayat** untuk daftar makan.

## Cara kerjanya
| Path | Penulis | Isi |
|---|---|---|
| `/miong/status` | alat | state, berat, kuota hari ini, error, `updatedAt` |
| `/miong/config` | app (alat mengisi nilai awal) | porsi, kuota, cooldown, jadwal `"07:00,18:00"`, volume, jam tenang |
| `/miong/command` | app | `{id, type: feed\|reset, ts}` |
| `/miong/ack` | alat | `{id, result}` jawaban untuk perintah terakhir |
| `/miong/history/{id}` | alat | tiap makan: waktu, sumber, target, aktual, hasil |

- Alat membaca perintah tiap ±4 detik dan pengaturan tiap ±20 detik.
- Pengaturan baru disimpan di flash alat dan baru diterapkan setelah dispensing selesai.
- Feed dari app mengabaikan cooldown tetapi tetap patuh kuota harian dan aturan "mangkuk harus kosong".
- Perintah lama sebelum alat menyala tidak dijalankan ulang.

## Keamanan
Login anonim berarti siapa pun yang punya `google-services.json` atau API key bisa membuat akun anonim sendiri
dan memicu feed. Rules membatasi nilai dan kuota di alat membatasi dampaknya, tapi untuk lebih aman
kunci akses ke akunmu saja (disarankan setelah semuanya jalan):

1. Salin ID app dari bagian bawah tab **Jadwal**, dan uid alat dari Serial Monitor (`Cloud uid: ...`).
2. Di tab **Data**, buat `miong/owners/<uid-app>: true` dan `miong/owners/<uid-alat>: true`.
3. Di rules, ganti setiap `auth != null` menjadi `root.child('miong/owners/' + auth.uid).exists()`.
   Contoh: `".read": "root.child('miong/owners/' + auth.uid).exists()"`.

Perhatikan: kalau data aplikasi dihapus atau app dipasang ulang, uid app berubah dan harus didaftarkan lagi.
Alat memakai refresh token tersimpan di flash, jadi uid-nya tetap.

Catatan teknis: koneksi TLS alat belum memverifikasi sertifikat server (`setInsecure()`), cukup untuk
perangkat rumahan tetapi bukan untuk data sensitif.
