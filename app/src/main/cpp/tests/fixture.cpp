#include "fixture.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>

namespace anicli::fg::tests {

namespace {

struct Json {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolean = false;
    double number = 0.0;
    std::string string;
    std::vector<Json> array;
    std::map<std::string, Json> object;

    const Json* find(const std::string& key) const {
        if (type != Type::Object) {
            return nullptr;
        }
        auto it = object.find(key);
        return it == object.end() ? nullptr : &it->second;
    }
};

class JsonParser {
public:
    JsonParser(const std::string& text, std::string& error)
        : text_(text), error_(error) {}

    bool parse(Json& out) {
        skipWhitespace();
        if (!parseValue(out)) {
            return false;
        }
        skipWhitespace();
        if (pos_ != text_.size()) {
            return fail("trailing characters in JSON");
        }
        return true;
    }

private:
    bool fail(const std::string& message) {
        if (error_.empty()) {
            error_ = message + " at offset " + std::to_string(pos_);
        }
        return false;
    }

    void skipWhitespace() {
        while (pos_ < text_.size() &&
               std::isspace(static_cast<unsigned char>(text_[pos_]))) {
            ++pos_;
        }
    }

    bool parseValue(Json& out) {
        skipWhitespace();
        if (pos_ >= text_.size()) {
            return fail("unexpected end of JSON");
        }
        const char c = text_[pos_];
        if (c == '{') {
            return parseObject(out);
        }
        if (c == '[') {
            return parseArray(out);
        }
        if (c == '"') {
            out = Json{};
            out.type = Json::Type::String;
            return parseString(out.string);
        }
        if (c == 't' || c == 'f') {
            if (text_.compare(pos_, 4, "true") == 0) {
                out = Json{};
                out.type = Json::Type::Bool;
                out.boolean = true;
                pos_ += 4;
                return true;
            }
            if (text_.compare(pos_, 5, "false") == 0) {
                out = Json{};
                out.type = Json::Type::Bool;
                out.boolean = false;
                pos_ += 5;
                return true;
            }
            return fail("invalid literal");
        }
        if (c == 'n' && text_.compare(pos_, 4, "null") == 0) {
            out = Json{};
            out.type = Json::Type::Null;
            pos_ += 4;
            return true;
        }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            return parseNumber(out);
        }
        return fail("unexpected character in JSON");
    }

    bool parseString(std::string& out) {
        if (pos_ >= text_.size() || text_[pos_] != '"') {
            return fail("expected string");
        }
        ++pos_;
        out.clear();
        while (pos_ < text_.size()) {
            const char c = text_[pos_++];
            if (c == '"') {
                return true;
            }
            if (c == '\\') {
                if (pos_ >= text_.size()) {
                    return fail("unterminated escape");
                }
                const char esc = text_[pos_++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        if (pos_ + 4 > text_.size()) {
                            return fail("bad unicode escape");
                        }
                        unsigned int code = 0;
                        for (int i = 0; i < 4; ++i) {
                            const char h = text_[pos_++];
                            code <<= 4;
                            if (h >= '0' && h <= '9') code |= static_cast<unsigned>(h - '0');
                            else if (h >= 'a' && h <= 'f') code |= static_cast<unsigned>(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') code |= static_cast<unsigned>(h - 'A' + 10);
                            else return fail("bad unicode hex");
                        }
                        if (code < 0x80) {
                            out.push_back(static_cast<char>(code));
                        } else if (code < 0x800) {
                            out.push_back(static_cast<char>(0xC0 | (code >> 6)));
                            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                        } else {
                            out.push_back(static_cast<char>(0xE0 | (code >> 12)));
                            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                        }
                        break;
                    }
                    default: return fail("unsupported escape");
                }
            } else {
                out.push_back(c);
            }
        }
        return fail("unterminated string");
    }

    bool parseNumber(Json& out) {
        const size_t start = pos_;
        if (text_[pos_] == '-') {
            ++pos_;
        }
        while (pos_ < text_.size() &&
               (std::isdigit(static_cast<unsigned char>(text_[pos_])) ||
                text_[pos_] == '.' || text_[pos_] == 'e' || text_[pos_] == 'E' ||
                text_[pos_] == '+' || text_[pos_] == '-')) {
            ++pos_;
        }
        const std::string token = text_.substr(start, pos_ - start);
        char* end = nullptr;
        const double value = std::strtod(token.c_str(), &end);
        if (end == token.c_str() || *end != '\0') {
            return fail("invalid number");
        }
        out = Json{};
        out.type = Json::Type::Number;
        out.number = value;
        return true;
    }

    bool parseArray(Json& out) {
        ++pos_;
        out = Json{};
        out.type = Json::Type::Array;
        skipWhitespace();
        if (pos_ < text_.size() && text_[pos_] == ']') {
            ++pos_;
            return true;
        }
        while (pos_ < text_.size()) {
            Json item;
            if (!parseValue(item)) {
                return false;
            }
            out.array.push_back(std::move(item));
            skipWhitespace();
            if (pos_ < text_.size() && text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < text_.size() && text_[pos_] == ']') {
                ++pos_;
                return true;
            }
            return fail("expected ',' or ']' in array");
        }
        return fail("unterminated array");
    }

    bool parseObject(Json& out) {
        ++pos_;
        out = Json{};
        out.type = Json::Type::Object;
        skipWhitespace();
        if (pos_ < text_.size() && text_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (pos_ < text_.size()) {
            skipWhitespace();
            std::string key;
            if (!parseString(key)) {
                return false;
            }
            skipWhitespace();
            if (pos_ >= text_.size() || text_[pos_] != ':') {
                return fail("expected ':' in object");
            }
            ++pos_;
            Json value;
            if (!parseValue(value)) {
                return false;
            }
            out.object[key] = std::move(value);
            skipWhitespace();
            if (pos_ < text_.size() && text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < text_.size() && text_[pos_] == '}') {
                ++pos_;
                return true;
            }
            return fail("expected ',' or '}' in object");
        }
        return fail("unterminated object");
    }

    const std::string& text_;
    std::string& error_;
    size_t pos_ = 0;
};

std::string lowerCopy(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

bool containsSyntheticMarker(const std::string& value) {
    const std::string lower = lowerCopy(value);
    return lower.find("synthetic") != std::string::npos ||
           lower.find("vector") != std::string::npos ||
           lower.find("drawn") != std::string::npos;
}

}  // namespace

std::string joinPath(const std::string& base_file_path, const std::string& relative) {
    if (!relative.empty() && relative[0] == '/') {
        return relative;
    }
    const size_t slash = base_file_path.find_last_of('/');
    if (slash == std::string::npos) {
        return relative;
    }
    return base_file_path.substr(0, slash + 1) + relative;
}

bool loadFixtureManifest(const std::string& manifest_path, TestFrameSequence& out,
                         std::string& error) {
    std::ifstream file(manifest_path, std::ios::binary);
    if (!file) {
        error = "cannot open manifest: " + manifest_path;
        return false;
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    const std::string text = buffer.str();

    Json root;
    JsonParser parser(text, error);
    if (!parser.parse(root) || root.type != Json::Type::Object) {
        if (error.empty()) {
            error = "manifest root must be a JSON object";
        }
        return false;
    }

    const Json* synthetic = root.find("synthetic_inputs_used");
    if (synthetic != nullptr && synthetic->type == Json::Type::Bool && synthetic->boolean) {
        error = "manifest declares synthetic_inputs_used";
        return false;
    }

    out = TestFrameSequence{};
    auto readString = [&](const char* key, std::string& dst, bool required) -> bool {
        const Json* value = root.find(key);
        if (value == nullptr || value->type != Json::Type::String) {
            if (required) {
                error = std::string("missing string field: ") + key;
                return false;
            }
            return true;
        }
        dst = value->string;
        return true;
    };
    auto readNumber = [&](const char* key, double& dst, bool required) -> bool {
        const Json* value = root.find(key);
        if (value == nullptr || value->type != Json::Type::Number) {
            if (required) {
                error = std::string("missing number field: ") + key;
                return false;
            }
            return true;
        }
        dst = value->number;
        return true;
    };

    if (!readString("package", out.package, false) ||
        !readString("source_episode", out.source_episode, true) ||
        !readString("source_path", out.source_path, true) ||
        !readString("provenance", out.provenance, true) ||
        !readString("pixel_format", out.pixel_format, true)) {
        return false;
    }
    double source_bytes = 0.0;
    double width = 0.0;
    double height = 0.0;
    double source_fps = 24.0;
    if (!readNumber("source_bytes", source_bytes, false) ||
        !readNumber("width", width, true) || !readNumber("height", height, true) ||
        !readNumber("source_fps", source_fps, false)) {
        return false;
    }
    out.source_bytes = static_cast<uint64_t>(std::max(0.0, source_bytes));
    out.width = static_cast<uint32_t>(std::max(0.0, width));
    out.height = static_cast<uint32_t>(std::max(0.0, height));
    out.source_fps = source_fps;

    const Json* frames = root.find("frames");
    if (frames == nullptr || frames->type != Json::Type::Array) {
        error = "missing frames array";
        return false;
    }
    for (const Json& item : frames->array) {
        if (item.type != Json::Type::Object) {
            error = "frame entry is not an object";
            return false;
        }
        const Json* path = item.find("path");
        const Json* pts = item.find("pts_ns");
        if (path == nullptr || path->type != Json::Type::String || pts == nullptr ||
            pts->type != Json::Type::Number) {
            error = "frame entry requires path and pts_ns";
            return false;
        }
        FixtureFrame frame{};
        frame.path = path->string;
        frame.pts_ns = static_cast<int64_t>(std::llround(pts->number));
        const Json* real = item.find("real");
        if (real != nullptr && real->type == Json::Type::Bool) {
            frame.real = real->boolean;
        }
        out.frames.push_back(std::move(frame));
    }

    const Json* segments = root.find("segments");
    if (segments == nullptr || segments->type != Json::Type::Array) {
        error = "missing segments array";
        return false;
    }
    for (const Json& item : segments->array) {
        if (item.type != Json::Type::Object) {
            error = "segment entry is not an object";
            return false;
        }
        const Json* start = item.find("start");
        const Json* end = item.find("end");
        const Json* label = item.find("label");
        if (start == nullptr || start->type != Json::Type::Number || end == nullptr ||
            end->type != Json::Type::Number || label == nullptr ||
            label->type != Json::Type::String) {
            error = "segment entry requires start, end, label";
            return false;
        }
        FixtureSegment segment{};
        segment.start = static_cast<int>(std::llround(start->number));
        segment.end = static_cast<int>(std::llround(end->number));
        segment.label = label->string;
        out.segments.push_back(std::move(segment));
    }

    const FixtureValidation validation = validateFixture(out);
    if (!validation.valid) {
        error = validation.error;
        return false;
    }
    return true;
}

FixtureValidation validateFixture(const TestFrameSequence& sequence) {
    FixtureValidation result;
    if (sequence.provenance != "RealCachedAnime") {
        result.error = "provenance must be RealCachedAnime";
        return result;
    }
    if (sequence.source_episode.empty()) {
        result.error = "source_episode is empty";
        return result;
    }
    if (sequence.source_path.empty()) {
        result.error = "source_path is empty";
        return result;
    }
    if (containsSyntheticMarker(sequence.source_path) ||
        containsSyntheticMarker(sequence.source_episode)) {
        result.error = "synthetic/vector marker in source metadata";
        return result;
    }
    if (sequence.width == 0 || sequence.height == 0 ||
        sequence.width > 7680 || sequence.height > 4320) {
        result.error = "invalid frame dimensions";
        return result;
    }
    const std::string format = lowerCopy(sequence.pixel_format);
    if (format != "rgba" && format != "yuv420p" && format != "yuv420") {
        result.error = "unsupported pixel_format: " + sequence.pixel_format;
        return result;
    }
    if (sequence.frames.size() < 100) {
        result.error = "corpus requires at least 100 real frames";
        return result;
    }
    int64_t last_pts = -1;
    for (const auto& frame : sequence.frames) {
        if (!frame.real) {
            result.error = "frame marked non-real: " + frame.path;
            return result;
        }
        if (frame.path.empty() || containsSyntheticMarker(frame.path)) {
            result.error = "frame path missing or synthetic marker: " + frame.path;
            return result;
        }
        if (frame.pts_ns <= last_pts) {
            result.error = "frame PTS must be strictly increasing";
            return result;
        }
        last_pts = frame.pts_ns;
    }
    int cut_count = 0;
    for (const auto& segment : sequence.segments) {
        const std::string label = lowerCopy(segment.label);
        if (label.find("synthetic") != std::string::npos ||
            label.find("vector") != std::string::npos) {
            result.error = "synthetic/vector segment label";
            return result;
        }
        if (segment.start < 0 || segment.end < segment.start ||
            segment.end >= static_cast<int>(sequence.frames.size())) {
            result.error = "segment index out of range";
            return result;
        }
        if (label == "cut") {
            ++cut_count;
            if (segment.start + 1 >= static_cast<int>(sequence.frames.size())) {
                result.error = "cut segment must reference a frame pair";
                return result;
            }
        }
    }
    result.cut_count = cut_count;
    result.segment_count = static_cast<int>(sequence.segments.size());
    if (cut_count < 5) {
        result.error = "corpus requires at least 5 cut pairs";
        return result;
    }
    result.valid = true;
    return result;
}

bool loadFrameRgba(const TestFrameSequence& sequence, const FixtureFrame& frame,
                   const std::string& manifest_path, std::vector<uint8_t>& rgba,
                   std::string& error) {
    const std::string path = joinPath(manifest_path, frame.path);
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        error = "cannot open real frame: " + path;
        return false;
    }
    const std::string format = lowerCopy(sequence.pixel_format);
    const size_t pixel_count =
            static_cast<size_t>(sequence.width) * static_cast<size_t>(sequence.height);
    if (format == "rgba") {
        const size_t expected = pixel_count * 4;
        rgba.resize(expected);
        file.read(reinterpret_cast<char*>(rgba.data()),
                  static_cast<std::streamsize>(expected));
        if (file.gcount() != static_cast<std::streamsize>(expected)) {
            error = "short RGBA frame: " + path;
            return false;
        }
        return true;
    }
    const size_t y_size = pixel_count;
    const size_t uv_size = pixel_count / 4;
    const size_t expected = y_size + uv_size * 2;
    std::vector<uint8_t> yuv(expected);
    file.read(reinterpret_cast<char*>(yuv.data()),
              static_cast<std::streamsize>(expected));
    if (file.gcount() != static_cast<std::streamsize>(expected)) {
        error = "short YUV420 frame: " + path;
        return false;
    }
    const uint8_t* y_plane = yuv.data();
    const uint8_t* u_plane = yuv.data() + y_size;
    const uint8_t* v_plane = u_plane + uv_size;
    const uint32_t w = sequence.width;
    const uint32_t h = sequence.height;
    const uint32_t cw = (w + 1) / 2;
    const uint32_t ch = (h + 1) / 2;
    rgba.resize(pixel_count * 4);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const float Y = static_cast<float>(y_plane[y * w + x]);
            const uint32_t ci = (y / 2) * cw + (x / 2);
            const float U = static_cast<float>(u_plane[ci]);
            const float V = static_cast<float>(v_plane[ci]);
            const float yy = std::max(0.0f, (Y - 16.0f) * 1.16438356f);
            const float cb = U - 128.0f;
            const float cr = V - 128.0f;
            const float r = yy + 1.79274107f * cr;
            const float g = yy - 0.21324861f * cb - 0.53290933f * cr;
            const float b = yy + 2.11240179f * cb;
            uint8_t* dst = rgba.data() + (static_cast<size_t>(y) * w + x) * 4;
            dst[0] = static_cast<uint8_t>(std::clamp(r, 0.0f, 255.0f));
            dst[1] = static_cast<uint8_t>(std::clamp(g, 0.0f, 255.0f));
            dst[2] = static_cast<uint8_t>(std::clamp(b, 0.0f, 255.0f));
            dst[3] = 255;
        }
    }
    (void)ch;
    return true;
}

}  // namespace anicli::fg::tests
