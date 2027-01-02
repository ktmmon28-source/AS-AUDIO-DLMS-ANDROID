## AS AUDIO DLMS 1.5.1

Pengolah audio digital stereo untuk Android: EQ 10 band, crossover, dynamics, output, preset, pemutar MP3 dan tab YouTube dengan DSP.

### Baru di 1.5.1
- Suara YouTube tidak lagi putus sebentar saat pindah ke aplikasi lain atau saat layar dimatikan

### Baru di 1.5
- AUTO FIR: tombol di layar EQ. Mengukur lewat mikrofon seperti Auto EQ, lalu membuat filter FIR 1024 tap fase linear dari hasil ukur (lebih halus dari EQ biasa, tanpa pergeseran fase)
- Tombol FIR : ON/OFF untuk membandingkan sebelum dan sesudah, kurva FIR tampil sebagai garis putih di grafik EQ
- EQ otomatis diratakan saat Auto FIR dipakai supaya koreksi tidak ganda; Auto EQ mematikan FIR untuk alasan yang sama
- KEMBALIKAN mengembalikan EQ dan FIR sekaligus
- Latensi FIR sekitar 10,7 ms (dirancang untuk 48 kHz), beban CPU sangat kecil
- FIR ikut tersimpan di preset; preset lama tanpa FIR tetap bisa dimuat

### Baru di 1.4.1
- Auto EQ lebih hati-hati di treble: koreksi di atas 2 kHz dibatasi makin kecil (sampai sekitar ±2,5 dB di 8 kHz), supaya suara tidak jadi mendem
- Pita di atas 8 kHz tidak dipakai mengukur (mikrofon HP paling tidak andal di sana)
- Volume otomatis dinaikkan sampai +2 dB bila hasil koreksi lebih banyak memotong
- Target baru TERANG (treble naik pelan), selain DATAR dan BASS +
- Penghalusan hasil ukur lebih lebar supaya tidak mengejar lembah sempit

### Baru di 1.4
- AUTO EQ: satu tombol di layar EQ. Aplikasi memutar pink noise, merekam lewat mikrofon HP, menghitung koreksi, lalu mengisi EQ 10 band
- Target kurva: DATAR atau BASS + (bass sedikit lebih kuat)
- Koreksi dibatasi ±6 dB, pita yang tertutup bising ruangan diabaikan
- Tombol KEMBALIKAN mengembalikan EQ ke kondisi sebelum Auto EQ
- Pengukuran otomatis berhenti dan EQ tidak diubah bila dibatalkan atau aplikasi pindah ke latar belakang

### Di 1.3
- EQ parametrik 10 band (32 Hz sampai 12 kHz), lebih halus untuk membentuk suara
- Preset lama dan preset bawaan (5 band) tetap terbaca, otomatis ditempatkan di band yang sesuai
- RTA dari mikrofon HP: tombol SUMBER di layar EQ, pilih KELUARAN atau MIKROFON. Hasil mikrofon untuk perbandingan, bukan angka mutlak
- Mikrofon mati otomatis saat keluar dari layar EQ atau aplikasi ke latar belakang

### Di 1.2
- Tampilan panel kontrol profesional: gelap dengan aksen merah
- Mode landscape: putar HP, layar jadi dua kolom (grafik di kiri, kontrol di kanan)
- Menu bawah baru: BERANDA, MIXER, PROSES, YOUTUBE, PRESET, TES
- PROSES menggabungkan EQ, DYN dan XO / OUT dalam satu tab
- Rotasi layar tidak lagi memulai ulang aplikasi

### Dari 1.1
- Tampilan lebih garang, dengan layar pembuka bermaskot
- Kontrol cepat di HOME: EQ, kompresor, limiter dan mono sekali sentuh
- 5 preset bawaan: FLAT, VOKAL JELAS, BASS GAHAR, KONSER, MALAM
- Analyzer spektrum (RTA) di belakang kurva EQ
- Tab TES: pink noise, sine, sweep dan klik polaritas
- Perbandingan A/B setelan
- Tetap memutar saat layar mati, dengan tombol Jeda dan Stop di notifikasi

### Pasang
1. Unduh file `.apk` di bawah.
2. Buka file itu di HP, izinkan pemasangan dari sumber ini kalau diminta.
3. Kalau sudah punya versi sebelumnya yang dipasang dari kunci yang sama, setelan dan preset tetap ada.

Butuh Android 10 (API 29) atau lebih baru. Periksa `.sha256` kalau mau memastikan file tidak berubah.

Catatan: fitur YouTube memakai situs YouTube di dalam aplikasi dan dimaksudkan untuk pemakaian pribadi.
