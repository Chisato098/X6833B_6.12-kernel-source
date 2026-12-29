# DLKM kandidat untuk pasangan E3.1 yang sudah ada

## Verifikasi CI tanpa input ponsel

Workflow BSP menjalankan `ci_stage.py` dan `ci_check.py` dari **satu build sumber
publik yang baru**. Profil `profiles/` hanya berisi nama modul. Tidak ada boot
image pengguna, ramdisk OEM, firmware, toolbox vendor, atau dump yang diunggah.
VM memuat modul dengan `finit_module` secara langsung; uji modprobe vendor
pada image E3.1 tetap merupakan uji lokal yang terpisah.

Hasil ini selalu ditandai `kind=source-ci`/`development=true`. Kernel dan
sertifikat hasil CI bukan otomatis pasangan untuk image E3.1 yang sudah ada.
CI mempertahankan dua kegagalan `-ENODEV` untuk LPM yang tidak diemulasikan,
menuntut inventori akhir tepat, dan menjalankan kontrol negatif. Status hijau
kontrak CI bukan klaim semua modul atau Android fisik berhasil boot.

**Eksperimental, belum siap flash.** Ini bukan bukti boot Android atau fungsi
hardware. Tidak ada partisi ponsel yang ditulis, resize, force-load, perubahan
vbmeta, atau unggahan dump. Tidak ada modul 5.10/4.19 yang dipakai sebagai modul
6.12. Kandidat E2 lama tidak boleh dicampur dengan E3.1.

## Pasangan yang diperiksa

Folder pengguna `Alarms/E3` ternyata berisi pasangan **E3.1-TKVFix**. Verifikasi
dilakukan terhadap arsip lokal pengguna, kernel dalam boot image, konfigurasi
tertanam, sertifikat, tabel ekspor kernel, dan modul ramdisk sebenarnya.

| Berkas | SHA-256 |
| --- | --- |
| `boot.img` | `6dd012c5bab2d720396d93278cb63ffef2a9d050fe3e0b297245ba23ba66065b` |
| `vendor_boot.img` | `fb4db04c3e03db220436028581b1dbdfdd1e4632686420d482a6a140371107e7` |
| Image mentah | `29933aa28f70b02f7f925c7df77f962c02491df83d95137ebc3d2dd93590f089` |

`assemble_e31.py` menggunakan 182 modul otomatis E3.1 tanpa menggantinya.
Modul TKV yang telah diperbaiki dipertahankan, bukan disalin dari v3b lama.
Sertifikat zram bertanda tangan cocok dengan kernel E3.1 dan byte signed tidak
diubah. Seluruh 10.531 ekspor vmlinux diverifikasi terhadap Image, bukan hanya
vermagic. Modul kedua memakai v3b yang sudah tersedia; tidak perlu kompilasi
kernel ulang untuk sekadar menyusun kandidat ini.

Hasil `candidate03-e31`:

* 128 modul otomatis tahap kedua dan 8 modul layanan RC; tidak ada duplikat
  modul yang sudah dimuat oleh ramdisk.
* 18.210 pemeriksaan CRC impor/penyedia pada urutan gabungan lulus.
* 37.847.040 byte, sesuai ukuran dump partisi asli; data ext4 37.167.104 byte,
  SHA256 hashtree, dua akar FEC, dan format footer `NONE` seperti komponen asli.
* 144 hash berkas serta 149 label/mode inode diperiksa ulang; 1.835 blok kosong.
* Dua pembuatan independen byte-identik:
  `f1e1a6a6fb0b86b2b3409147173a2fb4b93afa60cdba207ebb0e7f39d8ef53af`.

`NONE` bukan autentikasi OEM. Verifikasi hashtree/FEC bukan pembuktian bahwa
rantai vbmeta aktif akan menerima image baru. Jangan mematikan verifikasi,
mengganti vbmeta, atau resize partisi untuk mencoba mengatasinya.

## Menyusun kembali di workspace privat yang sudah disiapkan

Alat yang dipakai: Python/pyelftools, LLVM, OpenSSL, e2fsprogs dan frontend FEC
AOSP lokal. Persiapan sumber/alat native sebelumnya ada di `~/x6833b-dlkm/local`.
Tidak diperlukan build modul baru untuk langkah ini.

```sh
cd ~/x6833b-dlkm
source ./env.sh
python3 "$KERNEL_SRC/x6833b/dlkm/assemble_e31.py" build/candidate-baru \
  --target inputs/e31 --bundle inputs/v3b --stock stock --reference inputs/v2/bsp
python3 "$KERNEL_SRC/x6833b/dlkm/pack.py" build/candidate-baru --avbtool "$AVBTOOL"
python3 "$KERNEL_SRC/x6833b/dlkm/pack.py" build/candidate-baru --avbtool "$AVBTOOL" --verify
```

Gunakan direktori keluaran baru. Input `stock/` berasal dari dump baca-saja
partisi pengguna. `inputs/e31/` berasal dari pasangan yang dipilih pengguna dan
audit paket E3.1. `inputs/v3b/` berasal dari paket offline v3b milik pengguna.
Skrip privat `local/inspect_e3.py` memeriksa semua hash arsip, menyalin berkas
yang diperlukan, dan membaca kembali filesystem tanpa host mount. Jangan
mengunggah input tersebut atau firmware ke GitHub.

## Uji QEMU

`smoke.py` memakai Image asli, salinan modul awal asli, dan image DLKM yang
dipasang read-only di guest. `modprobe` asli vendor Android membaca metadata
melalui symlink `/vendor/lib/modules`. Init guest sintetis, bukan framework
Android. Tidak ada disk host, modem atau periferal ponsel yang diteruskan ke VM.

Fixture TKV menyediakan RAM sintetis pada alamat kontrak bootloader. Mesin
memiliki backing RAM sparse 3 GiB, tetapi `mem=768M` membatasi RAM Linux agar
uji tidak memerlukan alokasi fisik 3 GiB di Termux. Data TKV bukan data ponsel.
Opsi `--eas` hanya menambah tabel/topologi CPU sintetis; tidak pernah mengubah
DTB asli dalam vendor_boot.

```sh
python3 "$KERNEL_SRC/x6833b/dlkm/fixture.py" tests/fixture-baru.dtb --e31
python3 "$KERNEL_SRC/x6833b/dlkm/smoke.py" build/candidate-baru reports/uji-baru.log \
  --target inputs/e31 --dtb tests/fixture-baru.dtb --e31-fixture \
  --vendor-toolbox inputs/vendor-toolbox --timeout 200
```

Lihat JSON/log tiap uji untuk jumlah modul yang benar-benar hidup dan status
modprobe. Exit nonzero dan modul yang gagal **tetap dilaporkan sebagai gagal**.
Uji dengan `--direct --skip` adalah diagnosis VM saja, bukan kandidat lain.

## Batas yang belum terselesaikan

* E3.1 adalah ramdisk recovery yang sudah ada, bukan jaminan kompatibilitas
  Android normal. Urutan first stage, fstab, firmware, SELinux dan HAL fisik
  tetap perlu diuji pada perangkat dengan backup serta jalur rollback.
* RT9471/SC8548 dan algoritme fast-charge belum ditambahkan. Kebijakan charging
  serta modul clock-disable/debug yang sudah di ramdisk E3.1 tidak diubah oleh
  DLKM. Jangan mengandalkan charging kandidat ini.
* Sensor/power/EEPROM kamera, haptics, alternatif touch/audio dan coprocessor
  yang tidak dipakai tetap dikecualikan. Delapan modul stock aktif belum punya
  kandidat: `aw862xx_haptic`, `fair`, `fpsgo`, `look_around`, `pnpmgr`,
  `shrink_slabd`, `tran_fre`, dan `trans_sched`.
* Kesesuaian simbol tidak membuktikan ABI userspace GPU, modem, audio, sensor,
  Trustonic/KeyMint/Gatekeeper atau firmware. Tidak ada autentikasi yang diubah
  atau dilewati dan tidak ada klaim boot Android/SystemUI.

Laporan cakupan lengkap di `stock.tsv`. Simpan backup stock terpisah. Paket
kandidat tidak menyertakan dump, firmware privat, token, kunci privat, atau
perintah flash otomatis.
