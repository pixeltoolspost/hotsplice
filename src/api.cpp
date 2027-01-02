// SPDX-License-Identifier: GPL-3.0-only
#include "engine.hpp"
#include "internal.hpp"
#include "json_input.hpp"
#include <json-c/json.h>
#include <charconv>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <system_error>

namespace {
using patch::Failure;
using Json=std::unique_ptr<json_object,decltype(&json_object_put)>;

[[noreturn]] void invalid(const char* message) { throw Failure(HOTSPLICE_INVALID_ARGUMENT,message); }

const char* required(const char* value) {
    if (!value || !*value) invalid("a required path or position is missing");
    return value;
}

}
patch::Position patch::parse_position(std::string_view text,bool editor) {
    if (editor && (text.starts_with("tc:") || text.starts_with("df:") || text.starts_with("ndf:") ||
        text.starts_with("35mm4p:") || text=="head" || text=="tail" ||
        text.ends_with('f') || text.ends_with('s') || text.find_first_of("+-")!=text.npos))
        return {0,std::nullopt,text};
    if (text.find_first_of(":;")==std::string_view::npos) {
        uint64_t frame{};
        auto [end,error]=std::from_chars(text.data(),text.data()+text.size(),frame);
        if (error!=std::errc{} || end!=text.data()+text.size())
            invalid("frame indices must be unsigned decimal integers");
        return {frame,std::nullopt,{}};
    }
    const char* message="Enter timecode as HH:MM:SS:FF or HH:MM:SS;FF. Use three frame digits at 100 fps or higher.";
    if ((text.size()!=11 && text.size()!=12) || text[2]!=':' || text[5]!=':' ||
        (text[8]!=':' && text[8]!=';'))
        invalid(message);
    auto part=[&](size_t offset,size_t count) {
        unsigned value{};
        auto first=text.data()+offset;
        auto [end,error]=std::from_chars(first,first+count,value);
        if (error!=std::errc{} || end!=first+count) invalid(message);
        return value;
    };
    auto h=part(0,2),m=part(3,2),s=part(6,2),f=part(9,text.size()-9);
    if (h>=24 || m>=60 || s>=60) invalid(message);
    return {0,patch::TimecodePosition{h,m,s,f,text[8]==';'},{}};
}

namespace {
struct Outcome {
    patch::Report report;
    int status=HOTSPLICE_OK;
    std::string message;
};

template<class Work>
Outcome capture(Work work) {
    try {
        auto report=work();
        const auto status=report.status;
        auto message=std::move(report.message);
        return {std::move(report),status,std::move(message)};
    } catch (const Failure& error) {
        return {{},error.status,error.what()};
    } catch (const std::system_error& error) {
        return {{},HOTSPLICE_IO_ERROR,error.what()};
    } catch (const std::runtime_error& error) {
        return {{},HOTSPLICE_INPUT_REJECTED,error.what()};
    } catch (const std::exception& error) {
        return {{},HOTSPLICE_INTERNAL_ERROR,error.what()};
    } catch (...) {
        return {{},HOTSPLICE_INTERNAL_ERROR,"unexpected Hot/Splice failure"};
    }
}

patch::Report dispatch(const hotsplice_request_v1& request,const patch::Callbacks& callbacks) {
    uint32_t allowed=0;
    if (request.operation==HOTSPLICE_VERIFY) allowed=HOTSPLICE_FULL_DECODE|HOTSPLICE_ARCHIVE_VERIFY;
    if (request.operation==HOTSPLICE_APPLY || request.operation==HOTSPLICE_SPLICE)
        allowed=HOTSPLICE_FULL_DECODE|HOTSPLICE_ACCEPT_LEVELS;
    if (request.operation==HOTSPLICE_APPLY) allowed|=HOTSPLICE_PLAN_TEXT;
    if (request.operation==HOTSPLICE_RESOLVE_TIMECODE) allowed=HOTSPLICE_NEGATIVE_SLATE_OFFSET;
    if (request.operation==HOTSPLICE_SPLICE_AUDIO)
        allowed=HOTSPLICE_FULL_DECODE|HOTSPLICE_DETAILED_PROGRESS|HOTSPLICE_AUDIO_SAMPLE_START|HOTSPLICE_AUDIO_FADE;
    if (request.operation==HOTSPLICE_APPLY || request.operation==HOTSPLICE_SPLICE ||
        request.operation==HOTSPLICE_SPLICE_AUDIO) allowed|=HOTSPLICE_DRY_RUN;
    if (request.operation==HOTSPLICE_PLAN_MANY) allowed|=HOTSPLICE_PLAN_TEXT;
    if (request.operation==HOTSPLICE_SPLICE_MANY) allowed|=HOTSPLICE_ACCEPT_LEVELS|HOTSPLICE_FULL_DECODE|HOTSPLICE_DRY_RUN|HOTSPLICE_PLAN_TEXT;
    if (request.operation==HOTSPLICE_PLAN || request.operation==HOTSPLICE_PLAN_MANY ||
        request.operation==HOTSPLICE_APPLY || request.operation==HOTSPLICE_SPLICE || request.operation==HOTSPLICE_SPLICE_MANY)
        allowed|=HOTSPLICE_ALL_LEVELS;
    if (request.operation==HOTSPLICE_PLAN || request.operation==HOTSPLICE_PLAN_MANY ||
        request.operation==HOTSPLICE_SPLICE || request.operation==HOTSPLICE_SPLICE_MANY)
        allowed|=HOTSPLICE_PSE_NOT_TESTED;
    allowed|=HOTSPLICE_DETAILED_PROGRESS;
    if (request.flags & HOTSPLICE_PICTURE_CHECK && request.operation==HOTSPLICE_SPLICE_AUDIO)
        invalid("A sound fix leaves every picture as it was, so it has no picture check.");
    if (request.operation==HOTSPLICE_VERIFY || request.operation==HOTSPLICE_APPLY || request.operation==HOTSPLICE_SPLICE ||
        request.operation==HOTSPLICE_SPLICE_MANY) allowed|=HOTSPLICE_PICTURE_CHECK;
    if (request.flags & ~allowed) invalid("unsupported operation flags");
    if (bool(request.flags & HOTSPLICE_PICTURE_CHECK)!=(request.picture_check!=nullptr))
        invalid("A picture check needs both its flag and a decoder.");
    auto verification=(request.flags & HOTSPLICE_FULL_DECODE)?patch::Verification::FullDecode:
                                                              patch::Verification::SeamDecode;
    switch (request.operation) {
    case HOTSPLICE_INSPECT:
    case HOTSPLICE_DESCRIBE:
        return patch::inspect(required(request.input),request.operation==HOTSPLICE_INSPECT,callbacks);
    case HOTSPLICE_CHECK_DONOR:
        return patch::check_donor(required(request.master),required(request.patch),callbacks);
    case HOTSPLICE_RESOLVE_TIMECODE: {
        auto label=patch::parse_position(required(request.position),callbacks.editor);
        if (!label.timecode && label.editor.empty()) invalid("Enter a timecode label, such as 01:00:03:00.");
        if (request.first>UINT32_MAX) invalid("Enter a slate offset within the MOV picture range.");
        auto offset=int64_t(request.first);
        if (request.flags & HOTSPLICE_NEGATIVE_SLATE_OFFSET) offset=-offset;
        return patch::resolve_timecode(required(request.input),label,offset,callbacks);
    }
    case HOTSPLICE_PLAN: {
        callbacks.phase(HOTSPLICE_PREPARING);
        auto report=patch::plan(required(request.master),required(request.patch),request.first,
                                request.end,request.patch_first,callbacks);
        callbacks.phase(HOTSPLICE_COMPLETE);
        return report;
    }
    case HOTSPLICE_PLAN_MANY:
    case HOTSPLICE_SPLICE_MANY:
        return patch::plan_many(required(request.master),required(request.input),request.flags&HOTSPLICE_PLAN_TEXT,
                                request.operation==HOTSPLICE_SPLICE_MANY ? required(request.output) : nullptr,
                                verification,callbacks);
    case HOTSPLICE_APPLY:
        return patch::apply(required(request.input),required(request.output),verification,callbacks,
                            (request.flags&HOTSPLICE_PLAN_TEXT)!=0);
    case HOTSPLICE_SPLICE:
        return patch::splice(required(request.master),required(request.patch),
                             request.position ? std::optional(patch::parse_position(required(request.position),callbacks.editor)) : std::nullopt,
                             required(request.output),
                             verification,callbacks);
    case HOTSPLICE_SPLICE_AUDIO: {
        required(request.master);
        required(request.patch);
        required(request.output);
        if (request.position && (request.flags & HOTSPLICE_AUDIO_SAMPLE_START))
            invalid("Choose one audio start using -at or -at-sample.");
        if ((request.flags&HOTSPLICE_AUDIO_FADE) && request.audio_fade_samples<2)
            invalid("Choose a fade of at least two samples.");
        std::optional<patch::Position> at;
        if (request.position && std::string_view(request.position)!="bext") at=patch::parse_position(request.position,callbacks.editor);
        return patch::splice_audio(request,at,verification,callbacks);
    }
    case HOTSPLICE_VERIFY:
        return patch::verify(required(request.input),required(request.output),verification,callbacks);
    default:
        invalid("unknown operation");
    }
}

Json parse_list(const char* path) {
    patch::File file(required(path));
    constexpr size_t limit=1024*1024;
    if (!file.size() || file.size()>2*limit+2) invalid("batch list must be between 1 byte and 1 MiB");
    const auto raw=file.read(0,file.size());
    file.unchanged();
    auto bytes=patch::platform::decode_text({raw.begin(),raw.end()});
    if (bytes.empty() || bytes.size()>limit) invalid("batch list must be between 1 byte and 1 MiB");
    try {
        if (!patch::check_json(bytes,8)) invalid("batch list must be a nonempty JSON array");
    } catch (const patch::JsonKeyError& error) {
        invalid(error.what());
    }
    bytes.push_back(0);
    auto parser=std::unique_ptr<json_tokener,decltype(&json_tokener_free)>(
        json_tokener_new_ex(8),json_tokener_free);
    if (!parser) throw std::bad_alloc();
    json_tokener_set_flags(parser.get(),JSON_TOKENER_STRICT|JSON_TOKENER_VALIDATE_UTF8);
    Json parsed(json_tokener_parse_ex(parser.get(),bytes.data(),int(bytes.size())),json_object_put);
    if (!parsed || json_tokener_get_error(parser.get())!=json_tokener_success ||
        !json_object_is_type(parsed.get(),json_type_array) || !json_object_array_length(parsed.get()) ||
        json_tokener_get_parse_end(parser.get())!=bytes.size()-1)
        invalid("batch list must be a nonempty JSON array");
    return parsed;
}

const char* batch_string(json_object* job,const char* key) {
    json_object* value{};
    if (!json_object_object_get_ex(job,key,&value) || !json_object_is_type(value,json_type_string))
        invalid("each batch entry requires master, patch, at and output strings");
    auto text=required(json_object_get_string(value));
    if (std::strlen(text)!=size_t(json_object_get_string_len(value))) invalid("NUL in batch entry");
    return text;
}

Outcome batch(const hotsplice_request_v1& request) {
    if (request.flags & ~(HOTSPLICE_FULL_DECODE | HOTSPLICE_DETAILED_PROGRESS | HOTSPLICE_DRY_RUN | HOTSPLICE_PICTURE_CHECK | HOTSPLICE_ALL_LEVELS | HOTSPLICE_PSE_NOT_TESTED))
        invalid("unsupported batch flags");
    auto list=parse_list(request.input);
    auto size=json_object_array_length(list.get());
    std::vector<hotsplice_request_v1> jobs;
    jobs.reserve(size);
    for (size_t i=0;i<size;++i) {
        auto* entry=json_object_array_get_idx(list.get(),i);
        if (!json_object_is_type(entry,json_type_object) || json_object_object_length(entry)!=4)
            invalid("each batch entry requires master, patch, at and output strings");
        auto job=request;
        job.operation=HOTSPLICE_SPLICE;
        job.master=batch_string(entry,"master");
        job.patch=batch_string(entry,"patch");
        job.position=batch_string(entry,"at");
        job.output=batch_string(entry,"output");
        patch::parse_position(job.position,false);
        jobs.push_back(job);
    }
    Outcome outcome;
    std::string failed_result;
    std::string results="{\"jobs\":[";
    std::string summary;
    size_t completed=0;
    for (;completed<jobs.size();++completed) {
        const patch::Callbacks callbacks{request,completed,jobs.size()};
        auto result=capture([&] { return dispatch(jobs[completed],callbacks); });
        if (result.status!=HOTSPLICE_OK) {
            failed_result=result.report.json;
            outcome=std::move(result);
            break;
        }
        if (completed) results+=',';
        results+=result.report.json;
        if (request.flags&HOTSPLICE_DRY_RUN)
            summary+="Job "+std::to_string(completed+1)+". "+result.report.summary+"\n";
    }
    results+="],\"completed\":"+std::to_string(completed);
    if (outcome.status!=HOTSPLICE_OK) results+=",\"failed_index\":"+std::to_string(completed);
    if (!failed_result.empty()) results+=",\"failed_result\":"+failed_result;
    results+='}';
    outcome.report={std::move(results),std::move(summary)};
    return outcome;
}

bool valid_result(const hotsplice_result_v1* result) {
    return result && result->struct_size>=sizeof(*result) &&
           result->abi_version==HOTSPLICE_ABI_VERSION;
}

char* copy(const std::string& s) {
    if (s.empty()) return nullptr;
    auto* value=static_cast<char*>(std::malloc(s.size()+1));
    if (!value) throw std::bad_alloc();
    std::memcpy(value,s.c_str(),s.size()+1);
    return value;
}
}

extern "C" uint32_t hotsplice_abi_version() { return HOTSPLICE_ABI_VERSION; }

extern "C" void hotsplice_result_dispose(hotsplice_result_v1* result) {
    if (!valid_result(result)) return;
    std::free(const_cast<char*>(result->json));
    std::free(const_cast<char*>(result->message));
    std::free(const_cast<char*>(result->summary));
    result->json=result->message=result->summary=nullptr;
    result->status=HOTSPLICE_OK;
}

static int execute(const hotsplice_request_v1* incoming,hotsplice_result_v1* result,
                   patch::PreviewBinding* binding,const patch::EditorOptions* editor) {
    if (!valid_result(result) || result->json || result->message || result->summary)
        return HOTSPLICE_INVALID_ARGUMENT;
    try {
        constexpr auto original_size=offsetof(hotsplice_request_v1,audio_fade_samples);
        if (!incoming || incoming->struct_size<original_size ||
            incoming->abi_version!=HOTSPLICE_ABI_VERSION) {
            result->status=HOTSPLICE_INVALID_ARGUMENT;
            return int(result->status);
        }
        hotsplice_request_v1 normalized{};
        // Fields were added one at a time. Read the ones that the caller's header had.
        constexpr auto fade_size=offsetof(hotsplice_request_v1,picture_check);
        const auto received=incoming->struct_size>=sizeof normalized ? sizeof normalized :
                            incoming->struct_size>=fade_size ? fade_size : original_size;
        std::memcpy(&normalized,incoming,received);
        const auto* request=&normalized;
        Outcome outcome;
        if (request->operation==HOTSPLICE_BATCH) {
            auto validation=capture([&] {
                outcome=batch(*request);
                return patch::Report{};
            });
            if (validation.status!=HOTSPLICE_OK) outcome=std::move(validation);
        } else {
            outcome=capture([&] { return dispatch(*request,{.request=*request,.binding=binding,.editor=editor}); });
        }
        result->json=copy(outcome.report.json);
        result->summary=copy(outcome.report.summary);
        result->message=copy(outcome.message);
        result->status=outcome.status;
    } catch (...) {
        hotsplice_result_dispose(result);
        result->status=HOTSPLICE_INTERNAL_ERROR;
    }
    return int(result->status);
}

extern "C" int hotsplice_execute(const hotsplice_request_v1* request,hotsplice_result_v1* result) {
    return execute(request,result,nullptr,nullptr);
}

int patch::execute_cli(const hotsplice_request_v1* request,hotsplice_result_v1* result,
                       PreviewBinding* binding,const EditorOptions& editor) {
    if (binding) binding->matched=false;
    return execute(request,result,binding,&editor);
}
