#include "response.h"

#include "json/json.h"




bool query_less::operator() (queryKey e1, queryKey e2) const
{
    return std::lexicographical_compare(e1.Get().begin(), e1.Get().end(), e2.Get().begin(), e2.Get().end(), [](unsigned char a, unsigned char b){
                                        return toupper(a) < toupper(b);
                                        });
}

bool ci_comp::operator()(const headerName& lhs, const headerName& rhs) const
{
    return std::lexicographical_compare(lhs.Get().begin(), lhs.Get().end(), rhs.Get().begin(), rhs.Get().end(), [](unsigned char a, unsigned char b){
                                        return toupper(a) < toupper(b);
                                        });
}

namespace pml::restgoose
{
const httpMethod kGet    = httpMethod("GET");
const httpMethod kPost   = httpMethod("POST");
const httpMethod kPut    = httpMethod("PUT");
const httpMethod kPatch  = httpMethod("PATCH");
const httpMethod kDelete = httpMethod("DELETE");
const httpMethod kOptions = httpMethod("OPTIONS");


response::response(unsigned short nCode, const std::string& sReason) : nHttpCode(nCode), jsonData(Json::objectValue), contentType("application/json"), bFile(false)
{
    jsonData["success"] = (nCode >= 200 && nCode < 300);
    jsonData["reason"].append(sReason);
    jsonData["code"] = nCode;
}

response::response(unsigned short nCode) : nHttpCode(nCode), contentType("application/json"), bFile(false)
{}

response::response(unsigned short nCode, const Json::Value& jsData) : nHttpCode(nCode), jsonData(jsData), contentType("application/json"), bFile(false){}

response::response(const response& aResponse) : nHttpCode(aResponse.nHttpCode),
jsonData(aResponse.jsonData),
contentType(aResponse.contentType),
data(aResponse.data),
bFile(aResponse.bFile),
mHeaders(aResponse.mHeaders),
mExtraHeaders(aResponse.mExtraHeaders)
{
}


response& response::operator=(const response& aResponse)
{
    if(this != &aResponse)
    {
        nHttpCode = aResponse.nHttpCode;
        jsonData = aResponse.jsonData;
        contentType = aResponse.contentType;
        data = aResponse.data;
        bFile = aResponse.bFile;
        mHeaders = aResponse.mHeaders;
        mExtraHeaders = aResponse.mExtraHeaders;
    }
    return *this;

}


response::~response()=default;

}