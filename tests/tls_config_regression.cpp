#include "RestGoose.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace
{

bool write_file(const std::filesystem::path& path, const std::string& contents)
{
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << contents;
    return static_cast<bool>(file);
}

}

int main()
{
    using namespace pml::restgoose;

    const auto unique = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto directory = std::filesystem::temp_directory_path() /
                           ("restgoose-tls-config-" + std::to_string(unique));
    std::error_code error;
    if(!std::filesystem::create_directory(directory, error) || error)
    {
        std::cerr << "Could not create TLS regression directory: " << error.message() << "\n";
        return 1;
    }

    const auto certificate = directory / "certificate.pem";
    const auto emptyCertificate = directory / "empty-certificate.pem";
    const auto key = directory / "key.pem";
    const auto missingCertificate = directory / "missing-certificate.pem";
    const auto missingKey = directory / "missing-key.pem";
    const auto missingCa = directory / "missing-ca.pem";

    if(!write_file(certificate, "certificate data") || !write_file(key, "key data") ||
       !write_file(emptyCertificate, ""))
    {
        std::filesystem::remove_all(directory, error);
        std::cerr << "Could not create TLS regression files\n";
        return 1;
    }

    const auto rejectsCertificateAndKey = [](const std::filesystem::path& cert,
                                             const std::filesystem::path& keyPath)
    {
        Server server;
        return !server.Init(cert, keyPath, ipAddress("127.0.0.1"), 0, endpoint("/"), false);
    };
    const auto rejectsCa = [](const std::filesystem::path& ca,
                              const std::filesystem::path& cert,
                              const std::filesystem::path& keyPath)
    {
        Server server;
        return !server.Init(ca, cert, keyPath, ipAddress("127.0.0.1"), 0, endpoint("/"), false);
    };

    const bool rejectsMissingCertificate = rejectsCertificateAndKey(missingCertificate, key);
    const bool rejectsEmptyCertificate = rejectsCertificateAndKey(emptyCertificate, key);
    const bool rejectsMissingKey = rejectsCertificateAndKey(certificate, missingKey);
    const bool rejectsMissingCa = rejectsCa(missingCa, certificate, key);

    std::filesystem::remove_all(directory, error);
    if(error)
    {
        std::cerr << "Could not remove TLS regression directory: " << error.message() << "\n";
        return 1;
    }

    if(!rejectsMissingCertificate || !rejectsEmptyCertificate ||
       !rejectsMissingKey || !rejectsMissingCa)
    {
        std::cerr << "Server accepted TLS configuration with an unreadable or empty file\n";
        return 1;
    }

    return 0;
}
