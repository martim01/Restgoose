#include "rgutils.h"

#include <cstring>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <set>
#include <sstream>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "log.h"

#include "mongoose.h"


namespace pml::restgoose
{

std::filesystem::path create_tmp_file_name(const std::filesystem::path& path)
{
#ifdef _WIN32
    std::wstring directory = path.wstring();
    if(directory.empty() == false && directory.back() != L'/' && directory.back() != L'\\')
    {
        directory.push_back(L'\\');
    }

    wchar_t temporaryFile[MAX_PATH + 1]{};
    if(GetTempFileNameW(directory.c_str(), L"rgs", 0, temporaryFile) == 0)
    {
        pml::log::warning("pml::restgoose") << "Could not create temporary file in " << path;
        return {};
    }
    return std::filesystem::path(temporaryFile);
#else
    std::string pattern = (path / "restgoose-XXXXXX").string();
    const int fileDescriptor = mkstemp(pattern.data());
    if(fileDescriptor == -1)
    {
        pml::log::warning("pml::restgoose") << "Could not create temporary file in " << path;
        return {};
    }

    if(close(fileDescriptor) != 0)
    {
        std::error_code errorCode;
        std::filesystem::remove(pattern, errorCode);
        pml::log::warning("pml::restgoose") << "Could not close temporary file " << pattern;
        return {};
    }
    return std::filesystem::path(pattern);
#endif
}

std::vector<std::string> split_string(const std::string& str, char cSplit, size_t nMax)
{
    
    if(str.find(cSplit) == std::string::npos)
    {
        return {str};
    }
    
    std::vector<std::string> vSplit;
    std::istringstream f(str);
    std::string s;

    while (getline(f, s, cSplit))
    {
        if(s.empty() == false)
        {
            if(nMax == 0 || vSplit.size() < nMax)
            {
                vSplit.push_back(s);
            }
            else
            {
                vSplit[nMax-1] = vSplit[nMax-1]+cSplit+s;
            }
        }
    }
    return vSplit;
}
/*
void split_string(std::queue<std::string>& qSplit, const std::string& str, char cSplit)
{
    while(qSplit.empty() == false)
    {
        qSplit.pop();
    }

    std::istringstream f(str);
    std::string s;

    while (getline(f, s, cSplit))
    {
        if(s.empty() == false)
        {
            qSplit.push(s);
        }
    }
}
*/

bool cmp_no_case(std::string_view str1, std::string_view str2)
{
    return ((str1.size() == str2.size()) && std::equal(str1.begin(), str1.end(), str2.begin(), [](char c1, char c2)
    {
        return (c1==c2 || toupper(c1)==toupper(c2));
    }));
}

std::string create_path(std::string sPath)
{
    if(sPath[sPath.length()-1] != '/' && sPath[sPath.length()-1] != '\\')
    {
        sPath+= '/';
    }
    return sPath;
}

std::string& ltrim(std::string& s)
{
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), [](unsigned char ch){ return !std::isspace(ch);}));
    return s;
}
std::string& rtrim(std::string& s)
{
    s.erase(std::find_if(s.rbegin(), s.rend(), [](unsigned char ch){return !std::isspace(ch); }).base(), s.end());
    return s;
}
std::string& trim(std::string& s)
{
    return ltrim(rtrim(s));
}

std::string convert_from_json(const Json::Value& jsValue)
{
    Json::StreamWriterBuilder builder;
    builder["commentStyle"] = "None";
    builder["indentation"] = "";
    return Json::writeString(builder, jsValue);
}

std::optional<std::string> load_tls(const std::filesystem::path& path)
{
    std::ifstream ifFile;

    //attempt to open the file
    ifFile.open(path,std::ios::in);
    if(!ifFile.is_open())
    {
        pml::log::warning("TLS") << "Could not open " << path;
        return {};
    }

    std::stringstream isstr;
    isstr << ifFile.rdbuf();
    ifFile.close();
    if(isstr.str().empty())
    {
        pml::log::warning("TLS") << "File " << path << " is empty";
        return {};
    }
    return {isstr.str()};
}

std::optional<Json::Value> convert_to_json(const std::string& str)
{
    Json::CharReaderBuilder builder;
    auto pReader = builder.newCharReader();
    std::string err;
    Json::Value root;
    if (!pReader->parse(str.c_str(), str.c_str() + str.size(), &root, &err)) 
    {
        pml::log::error("pml::routemasterengine") << "Could not convert '" << str << "' to JSON: " << err;
        delete pReader;
        return {};
    }

    delete pReader;
    return root;
}

std::optional<Json::Value> convert_post_to_json(const std::vector<partData>& vData)
{
    if(vData.size() == 1)
    {
        return convert_to_json(vData[0].data.Get());
    }
    else if(vData.size() > 1)
    {
        Json::Value js;
        for(const auto& data : vData)
        {
            if(data.name.Get().empty() == false)
            {
                if(data.filepath.empty() == true)
                {
                    js[data.name.Get()] = data.data.Get();
                }
                else
                {
                    js[data.name.Get()]["name"] = data.data.Get();
                    js[data.name.Get()]["location"] = data.filepath.string();
                }
            }
        }
        return js;
    }
    return {};
}
bool is_proxy_needed(const endpoint& target, const endpoint& proxy, const std::set<endpoint>& setExcludedEndpoints)
{
    if(proxy.Get().empty()) return false;

    auto targetDomain = mg_url_host(target.Get().c_str());
    auto targetUrl = mg_str(target.Get().c_str());

    for(const auto& excluded : setExcludedEndpoints)
    {
        auto pattern = mg_str(excluded.Get().c_str());
        if(mg_match(targetDomain, pattern, nullptr) || mg_match(targetUrl, pattern, nullptr))
        {
            return false;
        }
    }
    return true;

}

std::string html_escape(const std::string& s)
{
    std::ostringstream ss;
    for(auto c : s)
    {
        switch(c)
        {
            case '&': ss << "&amp;"; break;
            case '<': ss << "&lt;"; break;
            case '>': ss << "&gt;"; break;
            case '"': ss << "&quot;"; break;
            case '\'': ss << "&#39;"; break;
            case '/': ss << "&#x2F;"; break;
            default: ss << c; break;
        }
    }
    return ss.str();
}

}
