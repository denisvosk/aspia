//
// Aspia Project
// Copyright (C) 2016-2024 Dmitry Chapyshev <dmitry@aspia.ru>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.
//

#include "common/http_file_downloader.h"

#include "base/environment.h"
#include "base/logging.h"
#include "base/net/curl_util.h"
#include "base/strings/unicode.h"

namespace common {

class HttpFileDownloader::Runner : public std::enable_shared_from_this<Runner>
{
public:
    Runner(std::shared_ptr<base::TaskRunner> owner_task_runner, Delegate* delegate)
        : owner_task_runner_(std::move(owner_task_runner)),
          delegate_(delegate)
    {
        DCHECK(owner_task_runner_);
        DCHECK(delegate_);
    }

    ~Runner()
    {
        dettach();
    }

    void dettach()
    {
        delegate_ = nullptr;
    }

    void onError(int error_code)
    {
        if (!owner_task_runner_->belongsToCurrentThread())
        {
            owner_task_runner_->postTask(std::bind(&Runner::onError, shared_from_this(), error_code));
            return;
        }

        if (delegate_)
        {
            delegate_->onFileDownloaderError(error_code);
            delegate_ = nullptr;
        }
    }

    void onCompleted()
    {
        if (!owner_task_runner_->belongsToCurrentThread())
        {
            owner_task_runner_->postTask(std::bind(&Runner::onCompleted, shared_from_this()));
            return;
        }

        if (delegate_)
        {
            delegate_->onFileDownloaderCompleted();
            delegate_ = nullptr;
        }
    }

    void onProgress(int percentage)
    {
        if (!owner_task_runner_->belongsToCurrentThread())
        {
            owner_task_runner_->postTask(std::bind(&Runner::onProgress, shared_from_this(), percentage));
            return;
        }

        if (delegate_)
            delegate_->onFileDownloaderProgress(percentage);
    }

private:
    std::shared_ptr<base::TaskRunner> owner_task_runner_;
    Delegate* delegate_ = nullptr;

    DISALLOW_COPY_AND_ASSIGN(Runner);
};

//--------------------------------------------------------------------------------------------------
HttpFileDownloader::HttpFileDownloader()
{
    LOG(LS_INFO) << "Ctor";
}

//--------------------------------------------------------------------------------------------------
HttpFileDownloader::~HttpFileDownloader()
{
    LOG(LS_INFO) << "Dtor";

    if (runner_)
        runner_->dettach();

    // The worker can still post a result. Keep its runner alive until join.
    thread_.stop();
}

//--------------------------------------------------------------------------------------------------
void HttpFileDownloader::start(std::u16string_view url,
                               std::shared_ptr<base::TaskRunner> owner_task_runner,
                               Delegate* delegate)
{
    LOG(LS_INFO) << "Starting http file downloader";
    url_ = url;
    runner_ = std::make_shared<Runner>(std::move(owner_task_runner), delegate);
    thread_.start(std::bind(&HttpFileDownloader::run, this));
}

//--------------------------------------------------------------------------------------------------
static int debugFunc(
    CURL* /* handle */, curl_infotype type, char* data, size_t size, void* /* clientp */)
{
    switch (type)
    {
        case CURLINFO_TEXT:
        {
            std::string_view message(data, size);

            if (message.ends_with("\n"))
                message = message.substr(0, message.size() - 1);
            if (message.ends_with("\r"))
                message = message.substr(0, message.size() - 1);

            LOG(LS_INFO) << message;
        }
        break;

        default:
            break;
    }

    return 0;
}

//--------------------------------------------------------------------------------------------------
void HttpFileDownloader::run()
{
    LOG(LS_INFO) << "run BEGIN";

    base::ScopedCURL curl;

    std::string url = base::local8BitFromUtf16(url_);

    curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0);
    curl_easy_setopt(curl.get(), CURLOPT_MAXREDIRS, 15);
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1);

    long verify_peer = 1;
    if (!secure_transport_required_ && base::Environment::has("ASPIA_NO_VERIFY_TLS_PEER"))
    {
        LOG(LS_INFO) << "ASPIA_NO_VERIFY_TLS_PEER defined";
        verify_peer = 0;
    }

    curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYPEER, verify_peer);
    curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl.get(), CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, 900L);
    curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_LIMIT, 128L);
    curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_TIME, 30L);
    if (secure_transport_required_)
    {
#if LIBCURL_VERSION_NUM >= 0x075500
        curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, "https");
        curl_easy_setopt(curl.get(), CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
        curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS, CURLPROTO_HTTPS);
        curl_easy_setopt(curl.get(), CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTPS);
#endif
    }

    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeDataCallback);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, this);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, progressCallback);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, this);
    curl_easy_setopt(curl.get(), CURLOPT_VERBOSE, 1);
    curl_easy_setopt(curl.get(), CURLOPT_DEBUGFUNCTION, debugFunc);

    base::ScopedCURLM multi_curl;
    curl_multi_add_handle(multi_curl.get(), curl.get());

    CURLMcode error_code = CURLM_OK;
    int still_running = 1;

    do
    {
        error_code = curl_multi_perform(multi_curl.get(), &still_running);
        if (!error_code)
        {
            // Wait for activity, timeout or "nothing".
            error_code = curl_multi_poll(multi_curl.get(), nullptr, 0, 1000, nullptr);
        }

        if (error_code)
        {
            LOG(LS_ERROR) << "curl_multi_poll failed: " << curl_multi_strerror(error_code)
                          << " (" << error_code << ")";
            break;
        }

        if (thread_.isStopping())
        {
            LOG(LS_INFO) << "Downloading canceled";
            break;
        }
    }
    while (still_running);

    CURLcode transfer_result = CURLE_FAILED_INIT;
    int pending_messages = 0;
    while (auto* message = curl_multi_info_read(multi_curl.get(), &pending_messages))
        if (message->msg == CURLMSG_DONE && message->easy_handle == curl.get())
            transfer_result = message->data.result;
    curl_multi_remove_handle(multi_curl.get(), curl.get());

    if (!thread_.isStopping())
    {
        if (error_code != CURLM_OK || transfer_result != CURLE_OK || data_.empty())
        {
            if (runner_)
                runner_->onError(error_code != CURLM_OK ? static_cast<int>(error_code) : static_cast<int>(transfer_result));
        }
        else
        {
            LOG(LS_INFO) << "Download is finished: " << data_.size() << " bytes";
            if (runner_)
                runner_->onCompleted();
        }
    }

    LOG(LS_INFO) << "run END";
}

//--------------------------------------------------------------------------------------------------
// static
size_t HttpFileDownloader::writeDataCallback(
    void* ptr, size_t size, size_t nmemb, HttpFileDownloader* self)
{
    size_t result = 0;

    if (self)
    {
        if (self->thread_.isStopping())
        {
            LOG(LS_INFO) << "Interrupted by user";
            return 0;
        }

        constexpr size_t limit = 512ULL * 1024 * 1024;
        if (size && nmemb > limit / size) return 0;
        result = size * nmemb;
        if (self->data_.size() > limit || result > limit - self->data_.size()) return 0;
        base::append(&self->data_, ptr, result);
    }

    return result;
}

//--------------------------------------------------------------------------------------------------
// static
int HttpFileDownloader::progressCallback(
    HttpFileDownloader* self, curl_off_t dltotal, curl_off_t dlnow, curl_off_t /* ultotal */, curl_off_t /* ulnow */)
{
    if (self && !self->thread_.isStopping())
    {
        int percentage = 0;
        if (dltotal > 0)
            percentage = static_cast<int>((static_cast<double>(dlnow) * 100.0) / static_cast<double>(dltotal));

        if (self->runner_)
            self->runner_->onProgress(percentage);
    }

    return 0;
}

} // namespace common
