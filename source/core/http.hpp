// Requêtes HTTPS (libcurl). Un Client garde sa connexion : un par fil d'exécution.
#pragma once
#include <atomic>
#include <string>
#include <vector>

namespace http {
void init(const std::string& caFile);
void shutdown();
const std::string& caFile();
std::string escape(const std::string& s);

struct Response {
    long status = 0;
    std::string body, error;
    bool ok() const { return error.empty() && status >= 200 && status < 300; }
    // Message affichable en cas d'échec.
    std::string why() const;
};

class Client {
public:
    Client();
    ~Client();
    Client(const Client&) = delete;
    // post vide : GET.
    Response request(const std::string& url, const std::vector<std::string>& headers = {},
                     const std::string& post = "", const std::atomic<bool>* cancel = nullptr);
private:
    void* curl_;
};
}
