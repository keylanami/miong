# Miong app (Kotlin + Jetpack Compose)

App Android untuk memantau dan mengatur feeder kucing Miong lewat Firebase Realtime Database.

- Mulai dari **FIREBASE_SETUP.md** (setup Firebase, firmware, dan menjalankan app).
- `database.rules.json`: rules yang ditempel di Firebase console.
- Kode ada di `app/src/main/java/com/miong/feeder/`: `Model.kt` (bentuk data), `Repo.kt` (akses Firebase),
  `MainViewModel.kt`, `Ui.kt` (layar Status, Jadwal, Riwayat).
- Butuh `app/google-services.json` dari proyek Firebase-mu (tidak disertakan).
- Belum dikompilasi di sisi pembuat: kalau Gradle sync atau build error, kirim pesan errornya.
