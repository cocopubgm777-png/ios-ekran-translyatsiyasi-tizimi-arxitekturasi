# iPhone Mirror — iPhone ekranini Windows'da ko'rsatish (0-bosqich prototipi)

iPhone ekrani USB kabel orqali Windows kompyuterida ko'rinadi: HEVC apparat kodlash, kadr navbatisiz uzatish, GPU dekodlash. Mac kerak emas: iOS ilovasini GitHub'ning bulutdagi Mac serveri yig'adi.

| Qism | Papka | Nima qiladi |
| --- | --- | --- |
| iOS ilova + Broadcast Extension | `ios/` | Ekranni oladi (ReplayKit), HEVC'da kodlaydi (VideoToolbox), 47800-portda uzatadi |
| Windows qabul qiluvchi | `windows/` | USB orqali ulanadi (Apple Mobile Device Service), dekodlaydi (FFmpeg D3D11VA), ko'rsatadi (SDL2 / Direct3D 11) |

Bu bosqichda: faqat video, faqat USB, 60 FPS. Audio, shifrlash va Wi-Fi keyingi bosqichlarda.

## 1. Ilovalarni yig'ish (GitHub, bepul)

1. https://github.com da akkaunt oching va yangi **public** repozitoriy yarating (public repolarda Mac serveri bepul).
2. Shu papkadagi barcha fayllarni repozitoriyga yuklang.
3. **Actions** bo'limida ikki jarayon avtomatik ishga tushadi:
   - `iOS ilova (IPA)` → artefakt: **iPhoneMirror-ipa**
   - `Windows qabul qiluvchi (EXE)` → artefakt: **iPhoneMirror-windows**
4. Tugagach (5–10 daqiqa), jarayonni ochib, pastdagi **Artifacts** bo'limidan ikkalasini yuklab oling va arxivdan chiqaring.

## 2. Windows'ni tayyorlash (bir marta)

1. **iTunes**'ni apple.com saytidan o'rnating (Microsoft Store versiyasi emas): https://www.apple.com/itunes/download/win64 . U iPhone USB drayveri va *Apple Mobile Device Service*ni o'rnatadi.
2. iPhone'ni USB bilan ulang, telefonda **"Trust / Ishonish"** ni bosing va parolni kiriting.
3. **Sideloadly**'ni o'rnating: https://sideloadly.io (Windows versiyasi).

## 3. Ilovani iPhone'ga o'rnatish

1. Sideloadly'ni oching, `iPhoneMirror.ipa` faylini oynaga torting.
2. Apple ID'ingizni kiriting (bepul akkaunt yetarli) va **Start** ni bosing.
3. iPhone'da: **Settings → Privacy & Security → Developer Mode** ni yoqing (telefon qayta yuklanadi).
4. iPhone'da: **Settings → General → VPN & Device Management** bo'limida Apple ID'ingizga **Trust** bering.

Bepul Apple ID bilan ilova 7 kun ishlaydi. Keyin Sideloadly'da qaytadan **Start** bosing.

## 4. Ishga tushirish

1. Kompyuterda `iphone-mirror.exe` ni oching. Sarlavhada holat ko'rinadi.
2. iPhone'da **iPhone Mirror** ilovasini oching, doira tugmani bosing, **MirrorBroadcast** → **Start Broadcast**.
   (Yoki: Boshqaruv markazi → ekran yozish tugmasini uzoq bosing → MirrorBroadcast.)
3. 1–2 soniyada ekran kompyuterda paydo bo'ladi.

| Tugma | Amal |
| --- | --- |
| F, F11 yoki ikki marta bosish | To'liq ekran |
| Esc | To'liq ekrandan chiqish |
| R | 90° burish (yo'nalish noto'g'ri bo'lsa) |
| Q | Chiqish |

Buyruq satri parametrlari: `--sw` (GPU o'rniga CPU dekodlash), `--port N`, `--tcp HOST:PORT` (USB o'rniga to'g'ridan-to'g'ri TCP, sinov uchun).

## Muammolar

| Belgi | Yechim |
| --- | --- |
| "Apple Mobile Device Service topilmadi" | iTunes'ni apple.com'dan o'rnating; `services.msc` da xizmat ishlayotganini tekshiring |
| "iPhone topilmadi" | Kabelni almashtiring, telefonda "Trust" bosing |
| "Start Broadcast ni bosing" holatida qoladi | Broadcast boshlanmagan yoki to'xtagan: qayta boshlang |
| Ekran qora yoki sekin | `iphone-mirror.exe --sw` bilan sinab ko'ring; video drayverni yangilang |
| Sideloadly xatosi "maximum number of apps" | Bepul akkauntda 3 ta ilova/10 ta App ID chegarasi: eskilarini o'chiring |

## Texnik tafsilotlar

- Protokol: har bir kadr = 24 baytlik sarlavha (`MRP1`, kodek, keyframe, yo'nalish, kadr raqami, vaqt, uzunlik) + Annex-B ma'lumot. Tafsilot: `ios/MirrorBroadcast/Protocol.swift`.
- Kechikishni kamaytirish: B-freymlar o'chiq, kodlovchida maksimal 1 kadr, tarmoq orqada qolsa kadr tashlanadi va keyframe so'raladi, desktop faqat eng yangi kadrni ko'rsatadi, V-Sync o'chiq.
- iPhone 12 Pro Max ekrani 60 Hz, shuning uchun 90/120 FPS bu telefonda qo'llanmaydi.
