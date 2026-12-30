// Bu dosya, CrxDogrulama.h içinde bildirimi yapılan CRX3 imza ve kimlik doğrulama fonksiyonunun gerçek çalışma mantığını içerir.
// Windows'un yerleşik BCrypt ve Crypt32 kütüphaneleri kullanılır, dışarıdan hiçbir kütüphane gerekmez.
// CRX3 biçimi: "Cr24" imzası, sürüm (3), başlık uzunluğu, protobuf biçiminde başlık, ardından ZIP arşivi.

#include "CrxDogrulama.h" // Bu dosyanın, hangi fonksiyonun gövdesini yazdığını bilmesi için kendi başlık dosyası eklenir
#include <windows.h> // Temel Windows türleri için eklenir
#include <bcrypt.h> // SHA-256 özeti ve imza doğrulama fonksiyonları için eklenir
#include <wincrypt.h> // Genel anahtar bilgisini (SubjectPublicKeyInfo) çözüp BCrypt anahtarına çeviren fonksiyonlar için eklenir
#include <cstdint> // uint8_t ve uint32_t gibi sabit boyutlu sayı türleri için eklenir

namespace CrxDogrulama
{
    // Başlıktaki tek bir imza kanıtını temsil eder, hangi anahtarın (SubjectPublicKeyInfo biçiminde) hangi imzayı ürettiğini tutar
    struct AnahtarKaniti
    {
        std::string genelAnahtar; // DER biçiminde SubjectPublicKeyInfo
        std::string imza; // İmzanın ham baytları
        bool ecdsaMi = false; // true ise ECDSA, false ise RSA imzasıdır
    };

    // Protobuf içinde bir "varint" (değişken uzunluklu tam sayı) okur, başarılıysa true döner ve konum ilerletilir
    static bool VarintOku(const std::string& veri, size_t& konum, uint64_t& deger)
    {
        deger = 0;
        for (int kaydirma = 0; kaydirma < 64; kaydirma += 7) // Bir varint en fazla on bayt sürer
        {
            if (konum >= veri.size()) { return false; } // Veri beklenenden önce bitti
            uint8_t bayt = static_cast<uint8_t>(veri[konum++]);
            deger |= static_cast<uint64_t>(bayt & 0x7F) << kaydirma; // Her baytın alt yedi biti değere eklenir
            if ((bayt & 0x80) == 0) { return true; } // Üst bit sıfırsa son bayttır
        }
        return false; // On baytta bitmeyen varint geçersizdir
    }

    // Protobuf mesajını gezer ve her alanı geri çağırmaya verir, sadece uzunluk belirtilmiş (wire type 2) alanlar geri çağırmaya iletilir, diğer türler wire type'a göre atlanır
    template <typename GeriCagirma>
    static bool AlanlariGez(const std::string& veri, GeriCagirma geriCagirma)
    {
        size_t konum = 0;
        while (konum < veri.size())
        {
            uint64_t etiket = 0;
            if (!VarintOku(veri, konum, etiket)) { return false; }
            uint64_t alanNo = etiket >> 3; // Etiketin üst bitleri alan numarasıdır
            uint64_t telTuru = etiket & 7; // Alt üç bit, verinin nasıl kodlandığını söyler
            if (telTuru == 2) // Uzunluk belirtilmiş veri (bayt dizisi veya iç içe mesaj)
            {
                uint64_t uzunluk = 0;
                if (!VarintOku(veri, konum, uzunluk)) { return false; }
                if (uzunluk > veri.size() - konum) { return false; } // Uzunluk, kalan veriyi aşıyor
                geriCagirma(alanNo, veri.substr(konum, static_cast<size_t>(uzunluk)));
                konum += static_cast<size_t>(uzunluk);
            }
            else if (telTuru == 0) { uint64_t yoksay = 0; if (!VarintOku(veri, konum, yoksay)) { return false; } } // Tam sayı alanı, bu bizi ilgilendirmez, atlanır
            else if (telTuru == 1) { if (veri.size() - konum < 8) { return false; } konum += 8; } // Sabit sekiz baytlık alan atlanır
            else if (telTuru == 5) { if (veri.size() - konum < 4) { return false; } konum += 4; } // Sabit dört baytlık alan atlanır
            else { return false; } // Bilinmeyen tel türü, güvenli ayrıştırma mümkün değil
        }
        return true;
    }

    // Verilen baytların SHA-256 özetini hesaplar, birden fazla parça sırayla özete eklenebilir
    static bool Sha256Hesapla(const std::vector<std::pair<const void*, size_t>>& parcalar, uint8_t ozet[32])
    {
        BCRYPT_ALG_HANDLE algoritma = nullptr;
        if (BCryptOpenAlgorithmProvider(&algoritma, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) { return false; }
        BCRYPT_HASH_HANDLE ozetNesnesi = nullptr;
        bool basarili = false;
        if (BCryptCreateHash(algoritma, &ozetNesnesi, nullptr, 0, nullptr, 0, 0) == 0)
        {
            basarili = true;
            for (const auto& parca : parcalar)
            {
                if (parca.second == 0) { continue; }
                if (BCryptHashData(ozetNesnesi, const_cast<PUCHAR>(static_cast<const UCHAR*>(parca.first)), static_cast<ULONG>(parca.second), 0) != 0) { basarili = false; break; }
            }
            if (basarili && BCryptFinishHash(ozetNesnesi, ozet, 32, 0) != 0) { basarili = false; }
            BCryptDestroyHash(ozetNesnesi);
        }
        BCryptCloseAlgorithmProvider(algoritma, 0);
        return basarili;
    }

    // ECDSA imzaları CRX3'te DER (ASN.1) biçimindedir, BCrypt ise r ve s değerlerinin yan yana, sabit uzunlukta durduğu ham biçimi bekler, bu fonksiyon dönüşümü yapar
    static bool EcdsaDerdenHamaCevir(const std::string& der, size_t sayiUzunlugu, std::vector<uint8_t>& ham)
    {
        size_t konum = 0;
        auto uzunlukOku = [&](size_t& sonuc) -> bool // DER uzunluk alanını okur (kısa ve uzun biçim)
        {
            if (konum >= der.size()) { return false; }
            uint8_t ilk = static_cast<uint8_t>(der[konum++]);
            if (ilk < 0x80) { sonuc = ilk; return true; }
            size_t baytSayisi = ilk & 0x7F;
            if (baytSayisi == 0 || baytSayisi > 2 || konum + baytSayisi > der.size()) { return false; }
            sonuc = 0;
            for (size_t i = 0; i < baytSayisi; i++) { sonuc = (sonuc << 8) | static_cast<uint8_t>(der[konum++]); }
            return true;
        };
        if (konum >= der.size() || static_cast<uint8_t>(der[konum++]) != 0x30) { return false; } // Başta SEQUENCE bekleniyor
        size_t dizilimUzunlugu = 0;
        if (!uzunlukOku(dizilimUzunlugu) || dizilimUzunlugu != der.size() - konum) { return false; }

        ham.assign(sayiUzunlugu * 2, 0);
        for (int i = 0; i < 2; i++) // Sırayla r ve s tam sayıları okunur
        {
            if (konum >= der.size() || static_cast<uint8_t>(der[konum++]) != 0x02) { return false; } // INTEGER bekleniyor
            size_t uzunluk = 0;
            if (!uzunlukOku(uzunluk) || uzunluk == 0 || uzunluk > der.size() - konum) { return false; }
            size_t baslangic = konum;
            while (uzunluk > 1 && der[baslangic] == 0) { baslangic++; uzunluk--; } // DER, yüksek bit işaret sanılmasın diye başa sıfır ekler, burada atılır
            if (uzunluk > sayiUzunlugu) { return false; } // Sayı, eğri boyutundan büyük olamaz
            for (size_t j = 0; j < uzunluk; j++) { ham[i * sayiUzunlugu + (sayiUzunlugu - uzunluk) + j] = static_cast<uint8_t>(der[baslangic + j]); } // Sayı, sabit uzunluğa sola sıfır doldurularak yazılır
            konum = baslangic + uzunluk;
        }
        return konum == der.size();
    }

    // Tek bir anahtar kanıtının imzasını, verilen özet üzerinden doğrular
    static bool KanitiDogrula(const AnahtarKaniti& kanit, const uint8_t ozet[32])
    {
        CERT_PUBLIC_KEY_INFO* anahtarBilgisi = nullptr;
        DWORD anahtarBilgisiBoyutu = 0;
        if (!CryptDecodeObjectEx(X509_ASN_ENCODING, X509_PUBLIC_KEY_INFO, reinterpret_cast<const BYTE*>(kanit.genelAnahtar.data()), static_cast<DWORD>(kanit.genelAnahtar.size()),
                                 CRYPT_DECODE_ALLOC_FLAG, nullptr, &anahtarBilgisi, &anahtarBilgisiBoyutu)) { return false; }

        BCRYPT_KEY_HANDLE anahtar = nullptr;
        bool basarili = false;
        if (CryptImportPublicKeyInfoEx2(X509_ASN_ENCODING, anahtarBilgisi, 0, nullptr, &anahtar)) // SubjectPublicKeyInfo, RSA veya ECC için doğrudan bir BCrypt anahtarına çevrilir
        {
            if (!kanit.ecdsaMi)
            {
                BCRYPT_PKCS1_PADDING_INFO dolgu = { BCRYPT_SHA256_ALGORITHM }; // RSASSA-PKCS1-v1_5 ve SHA-256
                basarili = BCryptVerifySignature(anahtar, &dolgu, const_cast<PUCHAR>(ozet), 32, reinterpret_cast<PUCHAR>(const_cast<char*>(kanit.imza.data())), static_cast<ULONG>(kanit.imza.size()), BCRYPT_PAD_PKCS1) == 0;
            }
            else
            {
                DWORD anahtarBitUzunlugu = 0, okunan = 0;
                if (BCryptGetProperty(anahtar, BCRYPT_KEY_LENGTH, reinterpret_cast<PUCHAR>(&anahtarBitUzunlugu), sizeof(anahtarBitUzunlugu), &okunan, 0) == 0 && anahtarBitUzunlugu >= 256)
                {
                    std::vector<uint8_t> hamImza;
                    if (EcdsaDerdenHamaCevir(kanit.imza, (anahtarBitUzunlugu + 7) / 8, hamImza))
                    {
                        basarili = BCryptVerifySignature(anahtar, nullptr, const_cast<PUCHAR>(ozet), 32, hamImza.data(), static_cast<ULONG>(hamImza.size()), 0) == 0;
                    }
                }
            }
            BCryptDestroyKey(anahtar);
        }
        LocalFree(anahtarBilgisi);
        return basarili;
    }

    // Bir genel anahtarın SHA-256 özetinin ilk 16 baytından, Chrome'un uzantı kimliğini (a-p arası harflerle, 32 karakter) üretir
    static bool KimlikUret(const std::string& genelAnahtar, std::wstring& kimlik, uint8_t ilkOnAltiBayt[16])
    {
        uint8_t ozet[32];
        if (!Sha256Hesapla({ { genelAnahtar.data(), genelAnahtar.size() } }, ozet)) { return false; }
        kimlik.clear();
        for (int i = 0; i < 16; i++)
        {
            ilkOnAltiBayt[i] = ozet[i];
            kimlik += static_cast<wchar_t>(L'a' + (ozet[i] >> 4)); // Her baytın üst dört biti bir harfe çevrilir
            kimlik += static_cast<wchar_t>(L'a' + (ozet[i] & 0x0F)); // Alt dört biti de bir harfe çevrilir
        }
        return true;
    }

    bool CRX3Dogrula(const std::vector<char>& crx, const std::wstring& beklenenEklentiId, size_t* zipBaslangici, std::wstring* hata)
    {
        auto basarisiz = [&](const wchar_t* neden) { if (hata != nullptr) { *hata = neden; } return false; }; // Hata mesajını yazıp false döndüren kısayol

        if (crx.size() < 12 || crx[0] != 'C' || crx[1] != 'r' || crx[2] != '2' || crx[3] != '4') { return basarisiz(L"Paket tanınan bir CRX dosyası değil."); }
        auto dortBaytOku = [&](size_t k) -> uint32_t
        {
            return static_cast<uint8_t>(crx[k]) | (static_cast<uint8_t>(crx[k + 1]) << 8) | (static_cast<uint8_t>(crx[k + 2]) << 16) | (static_cast<uint32_t>(static_cast<uint8_t>(crx[k + 3])) << 24);
        };
        if (dortBaytOku(4) != 3) { return basarisiz(L"Sadece CRX3 biçimi desteklenir, paket eski bir biçimde."); }
        uint32_t baslikUzunlugu = dortBaytOku(8);
        if (baslikUzunlugu == 0 || baslikUzunlugu > crx.size() - 12) { return basarisiz(L"Paket başlığı bozuk."); }
        size_t zipKonumu = 12 + static_cast<size_t>(baslikUzunlugu);

        std::string baslik(crx.data() + 12, baslikUzunlugu);
        std::vector<AnahtarKaniti> kanitlar;
        std::string imzaliBaslikVerisi;
        bool ayristirmaTamam = AlanlariGez(baslik, [&](uint64_t alanNo, const std::string& icerik)
        {
            if (alanNo == 2 || alanNo == 3) // 2: RSA kanıtı, 3: ECDSA kanıtı, ikisi de iç içe AsymmetricKeyProof mesajıdır
            {
                AnahtarKaniti kanit;
                kanit.ecdsaMi = (alanNo == 3);
                AlanlariGez(icerik, [&](uint64_t icAlanNo, const std::string& icIcerik)
                {
                    if (icAlanNo == 1) { kanit.genelAnahtar = icIcerik; } // public_key
                    else if (icAlanNo == 2) { kanit.imza = icIcerik; } // signature
                });
                if (!kanit.genelAnahtar.empty() && !kanit.imza.empty()) { kanitlar.push_back(kanit); }
            }
            else if (alanNo == 10000) { imzaliBaslikVerisi = icerik; } // signed_header_data
        });
        if (!ayristirmaTamam) { return basarisiz(L"Paket başlığı ayrıştırılamadı."); }
        if (kanitlar.empty() || imzaliBaslikVerisi.empty()) { return basarisiz(L"Pakette imza bilgisi yok."); }

        // İmzalı başlık verisinin içinden, paketin bildirdiği uzantı kimliği (crx_id, 16 bayt) okunur
        std::string bildirilenKimlik;
        AlanlariGez(imzaliBaslikVerisi, [&](uint64_t alanNo, const std::string& icerik) { if (alanNo == 1) { bildirilenKimlik = icerik; } });
        if (bildirilenKimlik.size() != 16) { return basarisiz(L"Paketin uzantı kimliği okunamadı."); }

        // İmzalanan veri: "CRX3 SignedData" + sıfır bayt + imzalı başlığın uzunluğu (4 bayt, küçük sonlu) + imzalı başlık verisi + ZIP arşivi
        static const char Onek[] = "CRX3 SignedData"; // On beş karakter
        const char sifirBayt = 0;
        uint32_t imzaliUzunluk = static_cast<uint32_t>(imzaliBaslikVerisi.size());
        uint8_t uzunlukBaytlari[4] = { static_cast<uint8_t>(imzaliUzunluk), static_cast<uint8_t>(imzaliUzunluk >> 8), static_cast<uint8_t>(imzaliUzunluk >> 16), static_cast<uint8_t>(imzaliUzunluk >> 24) };
        uint8_t ozet[32];
        if (!Sha256Hesapla({ { Onek, 15 }, { &sifirBayt, 1 }, { uzunlukBaytlari, 4 }, { imzaliBaslikVerisi.data(), imzaliBaslikVerisi.size() }, { crx.data() + zipKonumu, crx.size() - zipKonumu } }, ozet))
        {
            return basarisiz(L"Paket özeti hesaplanamadı.");
        }

        bool kimlikEslestiMi = false;
        for (const AnahtarKaniti& kanit : kanitlar)
        {
            if (!KanitiDogrula(kanit, ozet)) { return basarisiz(L"Paket imzası doğrulanamadı."); } // Başlıktaki HER imza geçerli olmak zorundadır
            std::wstring anahtarKimligi; uint8_t ilkBaytlar[16];
            if (KimlikUret(kanit.genelAnahtar, anahtarKimligi, ilkBaytlar) && memcmp(ilkBaytlar, bildirilenKimlik.data(), 16) == 0 && anahtarKimligi == beklenenEklentiId)
            {
                kimlikEslestiMi = true; // Hem paketin bildirdiği kimlikle hem de istenen uzantı kimliğiyle eşleşen bir imzalayan anahtar bulundu
            }
        }
        if (!kimlikEslestiMi) { return basarisiz(L"Paket, istenen uzantının imzalayan anahtarıyla eşleşmiyor."); }

        if (zipBaslangici != nullptr) { *zipBaslangici = zipKonumu; }
        return true;
    }
}
