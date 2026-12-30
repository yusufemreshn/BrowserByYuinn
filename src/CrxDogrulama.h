// Bu dosya, Chrome Web Mağazası'ndan indirilen bir CRX3 uzantı paketinin dijital imzasını ve kimliğini doğrulayan fonksiyonun bildirimini içerir.
// Doğrulama, Chrome'un kendi kullandığı şemayla yapılır: paket başlığındaki her imza, "CRX3 SignedData" önekiyle başlayan, imzalı başlık verisini ve ZIP arşivini kapsayan SHA-256 özeti üzerinden kontrol edilir,
// ve imzalayan anahtarlardan birinin özetinden türetilen uzantı kimliği, hem paketin kendi bildirdiği kimlikle hem de kullanıcının istediği uzantı kimliğiyle eşleşmek zorundadır.

#pragma once // Bu başlık dosyasının bir derleme biriminde yanlışlıkla birden fazla kez eklenmesini önler

#include <string> // Metin (std::wstring) türünü kullanmak için eklenir
#include <vector> // Paketin ham baytlarını tutmak için eklenir

namespace CrxDogrulama // Tüm doğrulama fonksiyonları, başka isimlerle çakışmaması için bu isim alanının içine konur
{
    // Bu fonksiyon, verilen ham CRX3 baytlarının imzasını ve kimliğini doğrular
    // beklenenEklentiId, kullanıcının istediği uzantının otuz iki karakterlik (a-p arası harflerden oluşan) kimliğidir
    // Başarılıysa true döner ve zipBaslangici'na paketin içindeki ZIP arşivinin başladığı bayt konumunu yazar
    // Başarısızsa false döner ve hata'ya, kullanıcıya gösterilebilecek kısa bir açıklama yazar (hata null olabilir)
    bool CRX3Dogrula(const std::vector<char>& crxBaytlari, const std::wstring& beklenenEklentiId, size_t* zipBaslangici, std::wstring* hata);
}
