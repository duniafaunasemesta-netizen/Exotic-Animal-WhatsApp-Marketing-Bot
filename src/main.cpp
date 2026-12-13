#include <iostream>
#include <fstream>
#include <string>
#include <vector>
#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <mutex>

#include "httplib.h"
#include "json.hpp"

#include <curl/curl.h>
#include <openssl/hmac.h>
#include <openssl/evp.h>
#include <sqlite3.h>

using namespace std;
using json = nlohmann::json;

string env(const char* key) {
    const char* value = getenv(key);
    return value ? value : "";
}

string TOKEN = env("WHATSAPP_TOKEN");
string PHONE_ID = env("PHONE_NUMBER_ID");
string VERIFY_TOKEN = env("VERIFY_TOKEN");
string APP_SECRET = env("META_APP_SECRET");
string API_VERSION = env("GRAPH_API_VERSION");
string BUSINESS_NAME = env("BUSINESS_NAME");

const string DATABASE = "customers.db";
const string PRODUCT_FILE = "data/products.json";

mutex dbMutex;

struct Product {
    int id;
    string name;
    string category;
    long long price;
    int stock;
    string description;
    bool available;
};

vector<Product> products;

// Format rupiah
string rupiah(long long value) {
    string number = to_string(value);

    for (int i = (int)number.size() - 3; i > 0; i -= 3) {
        number.insert(i, ".");
    }

    return "Rp" + number;
}

// Waktu WIB
tm jakartaTime() {
    time_t now = time(nullptr);
    now += 7 * 60 * 60;

    tm result{};

#ifdef _WIN32
    gmtime_s(&result, &now);
#else
    gmtime_r(&now, &result);
#endif

    return result;
}

// Senin-Sabtu 08.00-17.00
bool businessHours() {
    tm t = jakartaTime();

    if (t.tm_wday == 0) return false;

    return t.tm_hour >= 8 && t.tm_hour < 17;
}

// Load katalog produk
bool loadProducts() {
    ifstream file(PRODUCT_FILE);

    if (!file.is_open()) {
        cerr << "Gagal membuka katalog produk!" << endl;
        return false;
    }

    try {
        json data;
        file >> data;

        products.clear();

        for (const auto& item : data) {
            Product p;

            p.id = item.value("id", 0);
            p.name = item.value("name", "");
            p.category = item.value("category", "");
            p.price = item.value("price", 0LL);
            p.stock = item.value("stock", 0);
            p.description = item.value("description", "");
            p.available = item.value("available", false);

            products.push_back(p);
        }

        cout << "Katalog berhasil dimuat: "
             << products.size() << " produk." << endl;

        return true;

    } catch (const exception& e) {
        cerr << "Kesalahan katalog: " << e.what() << endl;
        return false;
    }
}

// Database pelanggan
bool initDatabase() {
    sqlite3* db = nullptr;

    if (sqlite3_open(DATABASE.c_str(), &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return false;
    }

    const char* sql =
        "CREATE TABLE IF NOT EXISTS customers ("
        "phone TEXT PRIMARY KEY,"
        "first_after_hours_reply INTEGER DEFAULT 0"
        ");";

    char* error = nullptr;

    int result = sqlite3_exec(
        db, sql, nullptr, nullptr, &error
    );

    if (error) {
        cerr << error << endl;
        sqlite3_free(error);
    }

    sqlite3_close(db);

    return result == SQLITE_OK;
}

// Balasan pertama di luar jam kerja.
// Database mencegah balasan berulang setelah restart.
bool firstAfterHoursReply(const string& phone) {
    lock_guard<mutex> lock(dbMutex);

    sqlite3* db = nullptr;

    if (sqlite3_open(DATABASE.c_str(), &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return false;
    }

    const char* sql =
        "INSERT OR IGNORE INTO customers "
        "(phone, first_after_hours_reply) "
        "VALUES (?, 1);";

    sqlite3_stmt* stmt = nullptr;

    bool first = false;

    if (sqlite3_prepare_v2(
        db, sql, -1, &stmt, nullptr
    ) == SQLITE_OK) {

        sqlite3_bind_text(
            stmt, 1, phone.c_str(), -1, SQLITE_TRANSIENT
        );

        if (sqlite3_step(stmt) == SQLITE_DONE) {
            first = sqlite3_changes(db) == 1;
        }
    }

    if (stmt) sqlite3_finalize(stmt);

    sqlite3_close(db);

    return first;
}

// Pencarian produk berdasarkan kata kunci
vector<Product> searchProducts(const string& message) {
    string query = message;

    transform(
        query.begin(), query.end(),
        query.begin(),
        [](unsigned char c) {
            return static_cast<char>(tolower(c));
        }
    );

    vector<Product> result;

    for (const auto& p : products) {
        if (!p.available || p.stock <= 0) continue;

        string name = p.name;
        string category = p.category;

        transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return tolower(c); });

        transform(category.begin(), category.end(),
                  category.begin(),
                  [](unsigned char c) { return tolower(c); });

        if (query.find(name) != string::npos ||
            query.find(category) != string::npos ||
            query.find("katalog") != string::npos ||
            query.find("produk") != string::npos ||
            query.find("harga") != string::npos ||
            query.find("jual") != string::npos) {

            result.push_back(p);
        }
    }

    return result;
}

// Membuat pesan marketing
string createMarketingMessage(const string& customerMessage) {
    vector<Product> found = searchProducts(customerMessage);

    string message =
        "Halo! Selamat datang di " + INDOEXOTIC_ANIMALS + "!\n\n"
        "Terima kasih sudah menghubungi kami. "
        "Saat ini Customer Service sedang di luar jam operasional.\n\n"
        "Sambil menunggu admin kami aktif kembali, "
        "silakan lihat pilihan hewan yang tersedia:\n\n";

    if (found.empty()) {
        message += "KATALOG HEWAN TERSEDIA:\n\n";

        for (const auto& p : products) {
            if (!p.available || p.stock <= 0) continue;

            message +=
                "Nama: " + p.name + "\n" +
                "Kategori: " + p.category + "\n" +
                "Harga: " + rupiah(p.price) + "\n" +
                "Stok: " + to_string(p.stock) + "\n\n";
        }

    } else {
        message += "PRODUK YANG MUNGKIN ANDA CARI:\n\n";

        for (const auto& p : found) {
            message +=
                "Nama: " + p.name + "\n" +
                "Kategori: " + p.category + "\n" +
                "Harga: " + rupiah(p.price) + "\n" +
                "Stok: " + to_string(p.stock) + "\n" +
                "Deskripsi: " + p.description + "\n\n";
        }
    }

    message +=
        "Ingin mengetahui detail salah satu produk?\n"
        "Balas dengan nama hewan yang Anda minati.\n\n"
        "Admin kami akan membantu Anda pada jam kerja:\n"
        "Senin-Jumat: 11.00-20.00 \n"
        "Sabtu-Minggu: 13.00-22.00.\n\n"
        "Terima kasih telah menghubungi kami!";

    return message;
}

// Verifikasi signature Meta
bool verifySignature(
    const string& body,
    const string& signature
) {
    if (signature.rfind("sha256=", 0) != 0 ||
        APP_SECRET.empty()) {
        return false;
    }

    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int length = 0;

    HMAC(
        EVP_sha256(),
        APP_SECRET.data(),
        (int)APP_SECRET.size(),
        reinterpret_cast<const unsigned char*>(body.data()),
        body.size(),
        digest,
        &length
    );

    stringstream ss;
    ss << "sha256=";

    for (unsigned int i = 0; i < length; i++) {
        ss << hex << setw(2) << setfill('0')
           << (int)digest[i];
    }

    string expected = ss.str();

    return expected.size() == signature.size() &&
        CRYPTO_memcmp(
            expected.data(),
            signature.data(),
            expected.size()
        ) == 0;
}

// Mengirim WhatsApp
bool sendMessage(
    const string& recipient,
    const string& message
) {
    CURL* curl = curl_easy_init();

    if (!curl) return false;

    string url =
        "https://graph.facebook.com/" +
        API_VERSION + "/" +
        PHONE_ID + "/messages";

    json payload = {
        {"messaging_product", "whatsapp"},
        {"recipient_type", "individual"},
        {"to", recipient},
        {"type", "text"},
        {"text", {
            {"preview_url", false},
            {"body", message}
        }}
    };

    string response;
    string body = payload.dump();

    struct curl_slist* headers = nullptr;

    headers = curl_slist_append(
        headers, "Content-Type: application/json"
    );

    string auth = "Authorization: Bearer " + TOKEN;

    headers = curl_slist_append(
        headers, auth.c_str()
    );

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());

    curl_easy_setopt(
        curl, CURLOPT_WRITEFUNCTION,
        +[](char* ptr, size_t size, size_t nmemb, void* data) {
            size_t total = size * nmemb;
            static_cast<string*>(data)->append(ptr, total);
            return total;
        }
    );

    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);

    CURLcode result = curl_easy_perform(curl);

    long status = 0;

    curl_easy_getinfo(
        curl, CURLINFO_RESPONSE_CODE, &status
    );

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (result != CURLE_OK || status < 200 || status >= 300) {
        cerr << "WhatsApp API error: "
             << response << endl;
        return false;
    }

    cout << "Marketing terkirim ke: "
         << recipient << endl;

    return true;
}

// Memproses pesan masuk
void processMessage(const json& msg) {
    if (!msg.contains("from") ||
        !msg.contains("id") ||
        msg.value("type", "") != "text") {
        return;
    }

    string customer = msg["from"].get<string>();
    string customerText =
        msg["text"].value("body", "");

    cout << "Customer: " << customer << endl;
    cout << "Pesan: " << customerText << endl;

    // Selama jam kerja, admin menangani pesan.
    if (businessHours()) {
        cout << "Jam operasional aktif." << endl;
        return;
    }

    // Hanya kirim sekali untuk setiap pelanggan.
    if (!firstAfterHoursReply(customer)) {
        cout << "Balasan pertama sudah pernah dikirim."
             << endl;
        return;
    }

    string reply = createMarketingMessage(customerText);

    sendMessage(customer, reply);
}

int main() {
    if (TOKEN.empty() || PHONE_ID.empty() ||
        VERIFY_TOKEN.empty() || APP_SECRET.empty() ||
        BUSINESS_NAME.empty()) {

        cerr << "Konfigurasi environment belum lengkap!"
             << endl;
        return 1;
    }

    if (API_VERSION.empty()) {
        cerr << "Isi GRAPH_API_VERSION terlebih dahulu."
             << endl;
        return 1;
    }

    if (!loadProducts() || !initDatabase()) {
        cerr << "Gagal menyiapkan sistem." << endl;
        return 1;
    }

    curl_global_init(CURL_GLOBAL_DEFAULT);

    httplib::Server server;

    // Verifikasi webhook
    server.Get("/webhook",
        [](const httplib::Request& req,
           httplib::Response& res) {

        string mode = req.get_param_value("hub.mode");
        string token = req.get_param_value("hub.verify_token");
        string challenge = req.get_param_value("hub.challenge");

        if (mode == "subscribe" && token == VERIFY_TOKEN) {
            res.status = 200;
            res.set_content(challenge, "text/plain");
        } else {
            res.status = 403;
            res.set_content("Verification failed", "text/plain");
        }
    });

    // Webhook pesan masuk
    server.Post("/webhook",
        [](const httplib::Request& req,
           httplib::Response& res) {

        string signature =
            req.get_header_value("X-Hub-Signature-256");

        if (!verifySignature(req.body, signature)) {
            res.status = 401;
            res.set_content("Invalid signature", "text/plain");
            return;
        }

        try {
            json data = json::parse(req.body);

            if (data.contains("entry")) {
                for (const auto& entry : data["entry"]) {
                    if (!entry.contains("changes")) continue;

                    for (const auto& change : entry["changes"]) {
                        if (!change.contains("value")) continue;

                        const auto& value = change["value"];

                        if (!value.contains("messages")) continue;

                        for (const auto& msg : value["messages"]) {
                            processMessage(msg);
                        }
                    }
                }
            }

            res.status = 200;
            res.set_content("EVENT_RECEIVED", "text/plain");

        } catch (const exception& e) {
            cerr << "Webhook error: " << e.what() << endl;
            res.status = 400;
            res.set_content("Bad Request", "text/plain");
        }
    });

    cout << "====================================" << endl;
    cout << " EXOTIC ANIMAL MARKETING BOT" << endl;
    cout << "====================================" << endl;
    cout << "Business: " << BUSINESS_NAME << endl;
    cout << "Jam kerja: 08.00-17.00 WIB" << endl;
    cout << "Server: Port 8080" << endl;

    bool started = server.listen("0.0.0.0", 8080);

    curl_global_cleanup();

    return started ? 0 : 1;
}
