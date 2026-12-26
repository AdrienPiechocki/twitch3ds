#include "lang.hpp"
#include "http.hpp"
#include <curl/curl.h>
#ifdef __3DS__
#include <sys/socket.h>
#endif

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

#ifdef __3DS__
// La fenêtre de réception par défaut de la console limite le débit.
int onSocket(void*, curl_socket_t fd, curlsocktype) {
    int size = 32 * 1024;  // valeur éprouvée par les lecteurs vidéo sur 3DS
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof size);
    return CURL_SOCKOPT_OK;
}
#endif

struct Progress {
    const std::atomic<bool>* cancel;
    std::atomic<size_t>* received;
};

int onProgress(void* user, curl_off_t, curl_off_t now, curl_off_t, curl_off_t) {
    Progress* progress = static_cast<Progress*>(user);
    progress->received->store(size_t(now));
    const std::atomic<bool>* cancel = progress->cancel;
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
    return std::string(tr("Erreur ", "Error ")) + std::to_string(status);
}

Client::Client() : curl_(curl_easy_init()) {}
Client::~Client() {
    if (curl_) curl_easy_cleanup(curl_);
}

Response Client::request(const std::string& url, const std::vector<std::string>& headers,
                         const std::string& post, const std::atomic<bool>* cancel, int stallSeconds) {
    Response res;
    CURL* c = curl_;
    if (!c) { res.error = tr("Mémoire insuffisante", "Out of memory"); return res; }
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
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, long(stallSeconds));
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_BUFFERSIZE, 32 * 1024L);
    if (compressed) curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, err);
#ifdef __3DS__
    curl_easy_setopt(c, CURLOPT_SOCKOPTFUNCTION, onSocket);
#endif
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, onData);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &res.body);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, onProgress);
    Progress progress{cancel, &received_};
    received_ = 0;
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, &progress);
    if (!gCa.empty()) curl_easy_setopt(c, CURLOPT_CAINFO, gCa.c_str());
    curl_slist* list = nullptr;
    for (const std::string& h : headers) list = curl_slist_append(list, h.c_str());
    if (list) curl_easy_setopt(c, CURLOPT_HTTPHEADER, list);
    if (!post.empty()) curl_easy_setopt(c, CURLOPT_COPYPOSTFIELDS, post.c_str());
    CURLcode rc = curl_easy_perform(c);
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &res.status);
    curl_off_t total = 0, connect = 0;
    curl_easy_getinfo(c, CURLINFO_TOTAL_TIME_T, &total);
    curl_easy_getinfo(c, CURLINFO_APPCONNECT_TIME_T, &connect);
    res.totalMs = int(total / 1000);
    res.connectMs = int(connect / 1000);
    curl_off_t dns = 0, tcp = 0;
    curl_easy_getinfo(c, CURLINFO_NAMELOOKUP_TIME_T, &dns);
    curl_easy_getinfo(c, CURLINFO_CONNECT_TIME_T, &tcp);
    res.dnsMs = int(dns / 1000);
    res.tcpMs = int(tcp / 1000);
    if (rc == CURLE_PEER_FAILED_VERIFICATION)
        res.error = tr("Certificat refusé : vérifiez la date de la console", "Certificate rejected: check the console date");
    else if (rc != CURLE_OK)
        res.error = err[0] ? err : curl_easy_strerror(rc);
    curl_slist_free_all(list);
    return res;
}
}
