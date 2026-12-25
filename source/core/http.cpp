#include "http.hpp"
#include <curl/curl.h>

namespace http {
namespace {
std::string gCa;
const size_t kMaxBody = 3 * 1024 * 1024;

size_t onData(char* p, size_t size, size_t n, void* user) {
    std::string* body = static_cast<std::string*>(user);
    if (body->size() + size * n > kMaxBody) return 0;
    body->append(p, size * n);
    return size * n;
}

int onProgress(void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    auto* cancel = static_cast<const std::atomic<bool>*>(user);
    return cancel && cancel->load() ? 1 : 0;
}
}

void init(const std::string& caFile) {
    gCa = caFile;
    curl_global_init(CURL_GLOBAL_DEFAULT);
}
void shutdown() { curl_global_cleanup(); }
const std::string& caFile() { return gCa; }

std::string escape(const std::string& s) {
    char* e = curl_easy_escape(nullptr, s.c_str(), int(s.size()));
    std::string out = e ? e : "";
    curl_free(e);
    return out;
}

std::string Response::why() const {
    if (!error.empty()) return error;
    return "Erreur " + std::to_string(status);
}

Client::Client() : curl_(curl_easy_init()) {}
Client::~Client() {
    if (curl_) curl_easy_cleanup(curl_);
}

Response Client::request(const std::string& url, const std::vector<std::string>& headers,
                         const std::string& post, const std::atomic<bool>* cancel) {
    Response res;
    CURL* c = curl_;
    if (!c) { res.error = "Mémoire insuffisante"; return res; }
    curl_easy_reset(c);  // conserve les connexions ouvertes
    char err[CURL_ERROR_SIZE] = {0};
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    // Chaque connexion chiffrée gardée ouverte coûte plusieurs centaines de Ko.
    curl_easy_setopt(c, CURLOPT_MAXCONNECTS, 2L);
    curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 4L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "Twitch3DS/1.0");
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 64L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 15L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_BUFFERSIZE, 16 * 1024L);
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, err);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, onData);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &res.body);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, onProgress);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, const_cast<std::atomic<bool>*>(cancel));
    if (!gCa.empty()) curl_easy_setopt(c, CURLOPT_CAINFO, gCa.c_str());
    curl_slist* list = nullptr;
    for (const std::string& h : headers) list = curl_slist_append(list, h.c_str());
    if (list) curl_easy_setopt(c, CURLOPT_HTTPHEADER, list);
    if (!post.empty()) curl_easy_setopt(c, CURLOPT_COPYPOSTFIELDS, post.c_str());
    CURLcode rc = curl_easy_perform(c);
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &res.status);
    if (rc == CURLE_PEER_FAILED_VERIFICATION)
        res.error = "Certificat refusé : vérifiez la date de la console";
    else if (rc != CURLE_OK)
        res.error = err[0] ? err : curl_easy_strerror(rc);
    curl_slist_free_all(list);
    return res;
}
}
