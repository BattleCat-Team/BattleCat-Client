// A Windows.Data.Json implementation for Wine/Proton prefixes.
//
// Wine's combase implements the Windows.Data.Json classes only as stubs: activating
// JsonObject succeeds but Parse/TryParse and most methods return E_NOTIMPL, and JsonArray
// cannot be activated at all. BattleCat's UPC runtime parses every backend reply with
// JsonObject::TryParse (client/common/https.cpp), so a game under Proton dies in UPC_Init.
//
// This DLL implements the three Json classes (value, object, array) with the interfaces
// the C++/WinRT projection calls: IJsonValue, IJsonObject, IJsonObjectWithDefaultValues,
// IJsonArray, the statics factories, IMap/IVector and their views and iterators. The play
// scripts copy it into the prefix's System32 and point the classes' registry
// ActivatableClassId DllPath at it; every other Wine WinRT class is untouched.
//
// Built with MinGW-w64 (see Build.sh / the Linux play scripts):
//   x86_64-w64-mingw32-g++ -shared -static -O2 -o battlecat-json.dll battlecat-json.cpp -lole32

#define INITGUID
#include <windows.h>
#include <winstring.h>
#include <inspectable.h>
#include <objbase.h>

#include <atomic>
#include <cmath>
#include <cwchar>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

// --------------------------------------------------------------------------- utilities

struct Combase {
    decltype(&WindowsCreateString) create_string = nullptr;
    decltype(&WindowsDeleteString) delete_string = nullptr;
    decltype(&WindowsGetStringRawBuffer) raw_buffer = nullptr;
    Combase() {
        HMODULE combase = LoadLibraryW(L"combase.dll");
        if (!combase) return;
        create_string = reinterpret_cast<decltype(&WindowsCreateString)>(GetProcAddress(combase, "WindowsCreateString"));
        delete_string = reinterpret_cast<decltype(&WindowsDeleteString)>(GetProcAddress(combase, "WindowsDeleteString"));
        raw_buffer = reinterpret_cast<decltype(&WindowsGetStringRawBuffer)>(GetProcAddress(combase, "WindowsGetStringRawBuffer"));
    }
};

const Combase& combase() {
    static const Combase instance;
    return instance;
}

std::wstring to_wstring(HSTRING value) {
    if (!value || !combase().raw_buffer) return {};
    UINT32 length = 0;
    const wchar_t* buffer = combase().raw_buffer(value, &length);
    return buffer ? std::wstring(buffer, length) : std::wstring{};
}

HSTRING to_hstring(const std::wstring& value) {
    HSTRING result = nullptr;
    if (combase().create_string) combase().create_string(value.data(), static_cast<UINT32>(value.size()), &result);
    return result;
}

void delete_hstring(HSTRING value) {
    if (value && combase().delete_string) combase().delete_string(value);
}

struct Node {
    enum class Type { Null, Boolean, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolean = false;
    double number = 0;
    std::wstring str;
    std::vector<std::shared_ptr<Node>> items;
    std::vector<std::pair<std::wstring, std::shared_ptr<Node>>> members;
};

using NodePtr = std::shared_ptr<Node>;

NodePtr make_node(Node::Type type) {
    auto node = std::make_shared<Node>();
    node->type = type;
    return node;
}

const NodePtr* find_member(const Node& object, const std::wstring& name) {
    for (const auto& [key, value] : object.members)
        if (key == name) return &value;
    return nullptr;
}

void set_member(Node& object, const std::wstring& name, NodePtr value) {
    for (auto& [key, existing] : object.members) {
        if (key == name) {
            existing = std::move(value);
            return;
        }
    }
    object.members.emplace_back(name, std::move(value));
}

// --------------------------------------------------------------------------- JSON text

void append_escaped(std::wstring& out, const std::wstring& value) {
    out += L'"';
    for (const wchar_t ch : value) {
        switch (ch) {
        case L'"': out += L"\\\""; break;
        case L'\\': out += L"\\\\"; break;
        case L'\b': out += L"\\b"; break;
        case L'\f': out += L"\\f"; break;
        case L'\n': out += L"\\n"; break;
        case L'\r': out += L"\\r"; break;
        case L'\t': out += L"\\t"; break;
        default:
            if (ch < 0x20) {
                wchar_t buffer[8];
                _snwprintf_s(buffer, 8, L"\\u%04x", static_cast<unsigned>(ch));
                out += buffer;
            } else out += ch;
        }
    }
    out += L'"';
}

std::wstring number_text(double value) {
    if (!std::isfinite(value)) return L"null";
    if (value == std::floor(value) && std::abs(value) <= 9007199254740991.0) {
        wchar_t buffer[32];
        _snwprintf_s(buffer, 32, L"%.0f", value);
        return buffer;
    }
    char buffer[64];
    snprintf(buffer, sizeof(buffer), "%.17g", value);
    return std::wstring(buffer, buffer + strlen(buffer));
}

void stringify_into(std::wstring& out, const Node& node) {
    switch (node.type) {
    case Node::Type::Null: out += L"null"; break;
    case Node::Type::Boolean: out += node.boolean ? L"true" : L"false"; break;
    case Node::Type::Number: out += number_text(node.number); break;
    case Node::Type::String: append_escaped(out, node.str); break;
    case Node::Type::Array:
        out += L'[';
        for (size_t i = 0; i < node.items.size(); ++i) {
            if (i) out += L',';
            stringify_into(out, *node.items[i]);
        }
        out += L']';
        break;
    case Node::Type::Object:
        out += L'{';
        for (size_t i = 0; i < node.members.size(); ++i) {
            if (i) out += L',';
            append_escaped(out, node.members[i].first);
            out += L':';
            stringify_into(out, *node.members[i].second);
        }
        out += L'}';
        break;
    }
}

std::wstring stringify(const Node& node) {
    std::wstring out;
    stringify_into(out, node);
    return out;
}

struct Parser {
    const wchar_t* text;
    size_t length;
    size_t at = 0;

    void whitespace() {
        while (at < length && (text[at] == L' ' || text[at] == L'\t' || text[at] == L'\n' || text[at] == L'\r')) ++at;
    }
    bool consume(wchar_t expected) {
        whitespace();
        if (at < length && text[at] == expected) {
            ++at;
            return true;
        }
        return false;
    }
    bool literal(const wchar_t* word) {
        const size_t count = wcslen(word);
        if (at + count <= length && std::wstring(text + at, count) == word) {
            at += count;
            return true;
        }
        return false;
    }
    bool hex4(unsigned& value) {
        if (at + 4 > length) return false;
        value = 0;
        for (int i = 0; i < 4; ++i) {
            const wchar_t ch = text[at++];
            value <<= 4;
            if (ch >= L'0' && ch <= L'9') value += static_cast<unsigned>(ch - L'0');
            else if (ch >= L'a' && ch <= L'f') value += static_cast<unsigned>(ch - L'a' + 10);
            else if (ch >= L'A' && ch <= L'F') value += static_cast<unsigned>(ch - L'A' + 10);
            else return false;
        }
        return true;
    }
    bool string_value(std::wstring& out) {
        if (at >= length || text[at] != L'"') return false;
        ++at;
        while (at < length) {
            const wchar_t ch = text[at++];
            if (ch == L'"') return true;
            if (ch == L'\\') {
                if (at >= length) return false;
                const wchar_t escaped = text[at++];
                switch (escaped) {
                case L'"': out += L'"'; break;
                case L'\\': out += L'\\'; break;
                case L'/': out += L'/'; break;
                case L'b': out += L'\b'; break;
                case L'f': out += L'\f'; break;
                case L'n': out += L'\n'; break;
                case L'r': out += L'\r'; break;
                case L't': out += L'\t'; break;
                case L'u': {
                    unsigned unit = 0;
                    if (!hex4(unit)) return false;
                    if (unit >= 0xd800 && unit <= 0xdbff && at + 1 < length && text[at] == L'\\' && text[at + 1] == L'u') {
                        const size_t save = at;
                        at += 2;
                        unsigned low = 0;
                        if (hex4(low) && low >= 0xdc00 && low <= 0xdfff)
                            unit = 0x10000 + ((unit - 0xd800) << 10) + (low - 0xdc00);
                        else at = save;
                    }
                    out += static_cast<wchar_t>(unit);
                    break;
                }
                default: return false;
                }
            } else if (ch < 0x20) return false;
            else out += ch;
        }
        return false;
    }
    bool value(NodePtr& out, int depth) {
        if (depth > 512) return false;
        whitespace();
        if (at >= length) return false;
        const wchar_t ch = text[at];
        if (ch == L'{') {
            ++at;
            out = make_node(Node::Type::Object);
            if (consume(L'}')) return true;
            for (;;) {
                whitespace();
                std::wstring key;
                if (!string_value(key)) return false;
                if (!consume(L':')) return false;
                NodePtr member;
                if (!value(member, depth + 1)) return false;
                set_member(*out, key, member);
                if (consume(L'}')) return true;
                if (!consume(L',')) return false;
            }
        }
        if (ch == L'[') {
            ++at;
            out = make_node(Node::Type::Array);
            if (consume(L']')) return true;
            for (;;) {
                NodePtr item;
                if (!value(item, depth + 1)) return false;
                out->items.push_back(item);
                if (consume(L']')) return true;
                if (!consume(L',')) return false;
            }
        }
        if (ch == L'"') {
            out = make_node(Node::Type::String);
            return string_value(out->str);
        }
        if (literal(L"true")) {
            out = make_node(Node::Type::Boolean);
            out->boolean = true;
            return true;
        }
        if (literal(L"false")) {
            out = make_node(Node::Type::Boolean);
            return true;
        }
        if (literal(L"null")) {
            out = make_node(Node::Type::Null);
            return true;
        }
        if (ch == L'-' || (ch >= L'0' && ch <= L'9')) {
            const size_t start = at;
            if (text[at] == L'-') ++at;
            if (at >= length) return false;
            if (text[at] == L'0') ++at;
            else {
                if (text[at] < L'1' || text[at] > L'9') return false;
                while (at < length && text[at] >= L'0' && text[at] <= L'9') ++at;
            }
            if (at < length && text[at] == L'.') {
                ++at;
                if (at >= length || text[at] < L'0' || text[at] > L'9') return false;
                while (at < length && text[at] >= L'0' && text[at] <= L'9') ++at;
            }
            if (at < length && (text[at] == L'e' || text[at] == L'E')) {
                ++at;
                if (at < length && (text[at] == L'+' || text[at] == L'-')) ++at;
                if (at >= length || text[at] < L'0' || text[at] > L'9') return false;
                while (at < length && text[at] >= L'0' && text[at] <= L'9') ++at;
            }
            out = make_node(Node::Type::Number);
            out->number = wcstod(std::wstring(text + start, at - start).c_str(), nullptr);
            return true;
        }
        return false;
    }
    bool parse(NodePtr& out) {
        if (!value(out, 0)) return false;
        whitespace();
        return at == length;
    }
};

bool parse_json(const std::wstring& text, NodePtr& out) {
    Parser parser{text.data(), text.size()};
    return parser.parse(out);
}

// --------------------------------------------------------------------------- interfaces

enum class JsonValueType : int { Null = 0, Boolean = 1, Number = 2, String = 3, Array = 4, Object = 5 };

struct IJsonValue : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_ValueType(JsonValueType* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE Stringify(HSTRING* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetString(HSTRING* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetNumber(double* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetBoolean(boolean* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetArray(IInspectable** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetObject(IInspectable** value) = 0;
};
struct IJsonObject : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetNamedValue(HSTRING name, IJsonValue** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetNamedValue(HSTRING name, IJsonValue* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetNamedObject(HSTRING name, IInspectable** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetNamedArray(HSTRING name, IInspectable** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetNamedString(HSTRING name, HSTRING* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetNamedNumber(HSTRING name, double* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetNamedBoolean(HSTRING name, boolean* value) = 0;
};
struct IJsonObjectWithDefaultValues : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetNamedValueOrDefault(HSTRING name, IJsonValue* default_value, IJsonValue** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetNamedObjectOrDefault(HSTRING name, IInspectable* default_value, IInspectable** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetNamedStringOrDefault(HSTRING name, HSTRING default_value, HSTRING* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetNamedArrayOrDefault(HSTRING name, IInspectable* default_value, IInspectable** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetNamedNumberOrDefault(HSTRING name, double default_value, double* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetNamedBooleanOrDefault(HSTRING name, boolean default_value, boolean* value) = 0;
};
struct IJsonArray : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetObjectAt(UINT32 index, IInspectable** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetArrayAt(UINT32 index, IInspectable** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetStringAt(UINT32 index, HSTRING* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetNumberAt(UINT32 index, double* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetBooleanAt(UINT32 index, boolean* value) = 0;
};
struct IMap : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE Lookup(HSTRING key, IJsonValue** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Size(UINT32* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE HasKey(HSTRING key, boolean* result) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetView(IInspectable** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE Insert(HSTRING key, IJsonValue* value, boolean* inserted) = 0;
    virtual HRESULT STDMETHODCALLTYPE Remove(HSTRING key) = 0;
    virtual HRESULT STDMETHODCALLTYPE Clear() = 0;
};
struct IMapView : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE Lookup(HSTRING key, IJsonValue** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Size(UINT32* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE HasKey(HSTRING key, boolean* result) = 0;
    virtual HRESULT STDMETHODCALLTYPE Split(IInspectable** first, IInspectable** rest) = 0;
};
struct IVector : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetAt(UINT32 index, IJsonValue** item) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Size(UINT32* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetView(IInspectable** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE IndexOf(IJsonValue* value, UINT32* index, boolean* found) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetAt(UINT32 index, IJsonValue* item) = 0;
    virtual HRESULT STDMETHODCALLTYPE InsertAt(UINT32 index, IJsonValue* item) = 0;
    virtual HRESULT STDMETHODCALLTYPE RemoveAt(UINT32 index) = 0;
    virtual HRESULT STDMETHODCALLTYPE Append(IJsonValue* item) = 0;
    virtual HRESULT STDMETHODCALLTYPE RemoveAtEnd() = 0;
    virtual HRESULT STDMETHODCALLTYPE Clear() = 0;
    virtual HRESULT STDMETHODCALLTYPE GetMany(UINT32 start_index, UINT32 capacity, IJsonValue** items, UINT32* return_value) = 0;
    virtual HRESULT STDMETHODCALLTYPE ReplaceAll(UINT32 count, IJsonValue** items) = 0;
};
struct IVectorView : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetAt(UINT32 index, IJsonValue** item) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Size(UINT32* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE IndexOf(IJsonValue* value, UINT32* index, boolean* found) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetMany(UINT32 start_index, UINT32 capacity, IJsonValue** items, UINT32* return_value) = 0;
};
struct IIterableValue : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE First(IInspectable** iterator) = 0;
};
struct IIteratorValue : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Current(IJsonValue** current) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_HasCurrent(boolean* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE MoveNext(boolean* result) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetMany(UINT32 capacity, IJsonValue** items, UINT32* return_value) = 0;
};
struct IIterablePair : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE First(IInspectable** iterator) = 0;
};
struct IIteratorPair : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Current(IInspectable** current) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_HasCurrent(boolean* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE MoveNext(boolean* result) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetMany(UINT32 capacity, IInspectable** items, UINT32* return_value) = 0;
};
struct IKeyValuePair : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Key(HSTRING* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Value(IJsonValue** value) = 0;
};
struct IStringable : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE ToString(HSTRING* value) = 0;
};
struct IActivationFactory : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE ActivateInstance(IInspectable** instance) = 0;
};
struct IJsonValueStatics : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE Parse(HSTRING input, IJsonValue** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE TryParse(HSTRING input, IJsonValue** result, boolean* succeeded) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateBooleanValue(boolean input, IJsonValue** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateNumberValue(double input, IJsonValue** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateStringValue(HSTRING input, IJsonValue** value) = 0;
};
struct IJsonValueStatics2 : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE CreateNullValue(IJsonValue** value) = 0;
};
struct IJsonObjectStatics : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE Parse(HSTRING input, IInspectable** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE TryParse(HSTRING input, IInspectable** result, boolean* succeeded) = 0;
};
struct IJsonArrayStatics : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE Parse(HSTRING input, IInspectable** value) = 0;
    virtual HRESULT STDMETHODCALLTYPE TryParse(HSTRING input, IInspectable** result, boolean* succeeded) = 0;
};
// Internal: lets our own objects hand their node to each other.
struct INodeAccess : IInspectable {
    virtual NodePtr STDMETHODCALLTYPE Node() = 0;
};

DEFINE_GUID(IID_IJsonValue, 0xa3219ecb, 0xf0b3, 0x4dcd, 0xbe, 0xee, 0x19, 0xd4, 0x8c, 0xd3, 0xed, 0x1e);
DEFINE_GUID(IID_IJsonObject, 0x064e24dd, 0x29c2, 0x4f83, 0x9a, 0xc1, 0x9e, 0xe1, 0x15, 0x78, 0xbe, 0xb3);
DEFINE_GUID(IID_IJsonObjectWithDefaultValues, 0xd960d2a2, 0xb7f0, 0x4f00, 0x8e, 0x44, 0xd8, 0x2c, 0xf4, 0x15, 0xea, 0x13);
DEFINE_GUID(IID_IJsonArray, 0x08c1ddb6, 0x0cbd, 0x4a9a, 0xb5, 0xd3, 0x2f, 0x85, 0x2d, 0xc3, 0x7e, 0x81);
DEFINE_GUID(IID_IJsonValueStatics, 0x5f6b544a, 0x2f53, 0x48e1, 0x91, 0xa3, 0xf7, 0x8b, 0x50, 0xa6, 0x34, 0x5c);
DEFINE_GUID(IID_IJsonValueStatics2, 0x1d9ecbe4, 0x3fe8, 0x4335, 0x83, 0x92, 0x93, 0xd8, 0xe3, 0x68, 0x65, 0xf0);
DEFINE_GUID(IID_IJsonObjectStatics, 0x2289f159, 0x54de, 0x45d8, 0xab, 0xcc, 0x22, 0x60, 0x3f, 0xa0, 0x66, 0xa0);
DEFINE_GUID(IID_IJsonArrayStatics, 0xdb1434a9, 0xe164, 0x499f, 0x93, 0xe2, 0x8a, 0x8f, 0x49, 0xbb, 0x90, 0xba);
DEFINE_GUID(IID_IMap, 0xc9d9a725, 0x786b, 0x5113, 0xb4, 0xb7, 0x9b, 0x61, 0x76, 0x4c, 0x22, 0x0b);
DEFINE_GUID(IID_IMapView, 0xeecd690c, 0x1ff3, 0x529f, 0x92, 0x3f, 0x9b, 0x1c, 0x31, 0xfd, 0x3d, 0x0f);
DEFINE_GUID(IID_IVector, 0xd44662bc, 0xdce3, 0x59a8, 0x92, 0x72, 0x4b, 0x21, 0x0f, 0x33, 0x90, 0x8b);
DEFINE_GUID(IID_IVectorView, 0xcffabb0f, 0x6bc4, 0x5ff6, 0x9b, 0x9e, 0x7a, 0x9d, 0xf6, 0xc6, 0x87, 0xc8);
DEFINE_GUID(IID_IIterableValue, 0xcb0492b6, 0x4113, 0x55cf, 0xb2, 0xc5, 0x99, 0xeb, 0x42, 0x8b, 0xa4, 0x93);
DEFINE_GUID(IID_IIteratorValue, 0x189eb512, 0x5a20, 0x5ec6, 0x98, 0x66, 0x60, 0xaf, 0x96, 0xf0, 0xd2, 0x3b);
DEFINE_GUID(IID_IIterablePair, 0xdfabb6e1, 0x0411, 0x5a8f, 0xaa, 0x87, 0x35, 0xe4, 0x71, 0x10, 0xf0, 0x99);
DEFINE_GUID(IID_IIteratorPair, 0xf948eac5, 0x33eb, 0x50f5, 0xb5, 0xaf, 0xe7, 0xce, 0xcf, 0x0e, 0x45, 0x01);
DEFINE_GUID(IID_IKeyValuePair, 0x4deecc89, 0xb0b8, 0x5ee8, 0xa5, 0x1d, 0x1c, 0x25, 0xad, 0x9a, 0x5b, 0x01);
DEFINE_GUID(IID_IStringable, 0x96369f54, 0x8eb6, 0x48f0, 0xab, 0x56, 0x26, 0x7a, 0x1f, 0xa8, 0xf6, 0x3d);
DEFINE_GUID(IID_IActivationFactory, 0x00000035, 0x0000, 0x0000, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46);
DEFINE_GUID(IID_INodeAccess, 0xb17c0001, 0x0000, 0x4a4a, 0x9a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01);

constexpr HRESULT E_JSON = E_INVALIDARG;
constexpr TrustLevel BASE_TRUST = BaseTrust;

// --------------------------------------------------------------------------- objects

struct RefCounted {
    std::atomic<long> refs{1};
    ULONG add_ref() { return static_cast<ULONG>(refs.fetch_add(1) + 1); }
    bool release() { return refs.fetch_sub(1) == 1; }
};

IJsonValue* wrap_value(const NodePtr& node);
IJsonObject* wrap_object(const NodePtr& node);
IJsonArray* wrap_array(const NodePtr& node);

bool node_of(IJsonValue* value, NodePtr& out) {
    if (!value) {
        out = make_node(Node::Type::Null);
        return true;
    }
    void* access = nullptr;
    if (SUCCEEDED(value->QueryInterface(IID_INodeAccess, &access)) && access) {
        out = static_cast<INodeAccess*>(access)->Node();
        static_cast<IUnknown*>(access)->Release();
        return out != nullptr;
    }
    HSTRING text = nullptr;
    if (FAILED(value->Stringify(&text))) return false;
    const bool ok = parse_json(to_wstring(text), out);
    delete_hstring(text);
    return ok;
}

NodePtr node_of(IJsonValue* value) {
    NodePtr node;
    return node_of(value, node) ? node : make_node(Node::Type::Null);
}

template <typename Impl>
HRESULT finish_query(Impl* self, REFIID iid, void** result, const std::pair<const GUID*, void*>* entries, size_t count) {
    *result = nullptr;
    for (size_t i = 0; i < count; ++i) {
        if (iid == *entries[i].first) {
            *result = entries[i].second;
            self->AddRef();
            return S_OK;
        }
    }
    return E_NOINTERFACE;
}

template <typename Impl>
HRESULT get_iids(const std::vector<GUID>& iids, ULONG* count, IID** values) {
    *count = static_cast<ULONG>(iids.size());
    auto* memory = static_cast<IID*>(CoTaskMemAlloc(sizeof(IID) * iids.size()));
    if (!memory) return E_OUTOFMEMORY;
    for (size_t i = 0; i < iids.size(); ++i) memory[i] = iids[i];
    *values = memory;
    return S_OK;
}

struct ValueImpl final : RefCounted, IJsonValue, IStringable, INodeAccess {
    NodePtr node;
    explicit ValueImpl(NodePtr value) : node(std::move(value)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        const std::pair<const GUID*, void*> entries[] = {
            {&IID_IUnknown, static_cast<IJsonValue*>(this)},
            {&IID_IInspectable, static_cast<IJsonValue*>(this)},
            {&IID_IJsonValue, static_cast<IJsonValue*>(this)},
            {&IID_IStringable, static_cast<IStringable*>(this)},
            {&IID_INodeAccess, static_cast<INodeAccess*>(this)},
        };
        return finish_query(this, iid, result, entries, std::size(entries));
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return add_ref(); }
    ULONG STDMETHODCALLTYPE Release() override {
        if (release()) {
            delete this;
            return 0;
        }
        return static_cast<ULONG>(refs.load());
    }
    HRESULT STDMETHODCALLTYPE GetIids(ULONG* count, IID** values) override {
        return get_iids<ValueImpl>({IID_IJsonValue, IID_IStringable}, count, values);
    }
    HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING* value) override {
        *value = to_hstring(L"Windows.Data.Json.JsonValue");
        return *value ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel* value) override { *value = BASE_TRUST; return S_OK; }
    NodePtr STDMETHODCALLTYPE Node() override { return node; }

    HRESULT STDMETHODCALLTYPE get_ValueType(JsonValueType* value) override {
        *value = static_cast<JsonValueType>(static_cast<int>(node->type));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Stringify(HSTRING* value) override {
        *value = to_hstring(stringify(*node));
        return *value ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE ToString(HSTRING* value) override { return Stringify(value); }
    HRESULT STDMETHODCALLTYPE GetString(HSTRING* value) override {
        if (node->type != Node::Type::String) return E_JSON;
        *value = to_hstring(node->str);
        return *value ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE GetNumber(double* value) override {
        if (node->type != Node::Type::Number) return E_JSON;
        *value = node->number;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetBoolean(boolean* value) override {
        if (node->type != Node::Type::Boolean) return E_JSON;
        *value = node->boolean ? TRUE : FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetArray(IInspectable** value) override {
        if (node->type != Node::Type::Array) return E_JSON;
        *value = reinterpret_cast<IInspectable*>(wrap_array(node));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetObject(IInspectable** value) override {
        if (node->type != Node::Type::Object) return E_JSON;
        *value = reinterpret_cast<IInspectable*>(wrap_object(node));
        return S_OK;
    }
};

struct MapViewImpl final : RefCounted, IMapView {
    NodePtr node;
    explicit MapViewImpl(NodePtr value) : node(std::move(value)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        const std::pair<const GUID*, void*> entries[] = {
            {&IID_IUnknown, static_cast<IMapView*>(this)},
            {&IID_IInspectable, static_cast<IMapView*>(this)},
            {&IID_IMapView, static_cast<IMapView*>(this)},
        };
        return finish_query(this, iid, result, entries, std::size(entries));
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return add_ref(); }
    ULONG STDMETHODCALLTYPE Release() override {
        if (release()) { delete this; return 0; }
        return static_cast<ULONG>(refs.load());
    }
    HRESULT STDMETHODCALLTYPE GetIids(ULONG* count, IID** values) override { return get_iids<MapViewImpl>({IID_IMapView}, count, values); }
    HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING* value) override { *value = to_hstring(L"Windows.Foundation.Collections.MapView"); return *value ? S_OK : E_OUTOFMEMORY; }
    HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel* value) override { *value = BASE_TRUST; return S_OK; }
    HRESULT STDMETHODCALLTYPE Lookup(HSTRING key, IJsonValue** value) override {
        const auto* member = find_member(*node, to_wstring(key));
        if (!member) return E_JSON;
        *value = wrap_value(*member);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_Size(UINT32* value) override { *value = static_cast<UINT32>(node->members.size()); return S_OK; }
    HRESULT STDMETHODCALLTYPE HasKey(HSTRING key, boolean* result) override { *result = find_member(*node, to_wstring(key)) ? TRUE : FALSE; return S_OK; }
    HRESULT STDMETHODCALLTYPE Split(IInspectable** first, IInspectable** rest) override {
        *first = reinterpret_cast<IInspectable*>(new MapViewImpl(node));
        *rest = nullptr;
        return S_OK;
    }
};

struct VectorViewImpl final : RefCounted, IVectorView {
    NodePtr node;
    explicit VectorViewImpl(NodePtr value) : node(std::move(value)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        const std::pair<const GUID*, void*> entries[] = {
            {&IID_IUnknown, static_cast<IVectorView*>(this)},
            {&IID_IInspectable, static_cast<IVectorView*>(this)},
            {&IID_IVectorView, static_cast<IVectorView*>(this)},
        };
        return finish_query(this, iid, result, entries, std::size(entries));
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return add_ref(); }
    ULONG STDMETHODCALLTYPE Release() override {
        if (release()) { delete this; return 0; }
        return static_cast<ULONG>(refs.load());
    }
    HRESULT STDMETHODCALLTYPE GetIids(ULONG* count, IID** values) override { return get_iids<VectorViewImpl>({IID_IVectorView}, count, values); }
    HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING* value) override { *value = to_hstring(L"Windows.Foundation.Collections.VectorView"); return *value ? S_OK : E_OUTOFMEMORY; }
    HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel* value) override { *value = BASE_TRUST; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetAt(UINT32 index, IJsonValue** item) override {
        if (index >= node->items.size()) return E_JSON;
        *item = wrap_value(node->items[index]);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_Size(UINT32* value) override { *value = static_cast<UINT32>(node->items.size()); return S_OK; }
    HRESULT STDMETHODCALLTYPE IndexOf(IJsonValue* value, UINT32* index, boolean* found) override {
        const NodePtr wanted = node_of(value);
        *found = FALSE;
        *index = 0;
        for (size_t i = 0; i < node->items.size(); ++i) {
            if (node->items[i] == wanted) {
                *index = static_cast<UINT32>(i);
                *found = TRUE;
                break;
            }
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetMany(UINT32 start_index, UINT32 capacity, IJsonValue** items, UINT32* return_value) override {
        UINT32 count = 0;
        while (start_index + count < node->items.size() && count < capacity) {
            items[count] = wrap_value(node->items[start_index + count]);
            ++count;
        }
        *return_value = count;
        return S_OK;
    }
};

struct KeyValuePairImpl final : RefCounted, IKeyValuePair {
    std::wstring key;
    NodePtr value_node;
    KeyValuePairImpl(std::wstring name, NodePtr value) : key(std::move(name)), value_node(std::move(value)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        const std::pair<const GUID*, void*> entries[] = {
            {&IID_IUnknown, static_cast<IKeyValuePair*>(this)},
            {&IID_IInspectable, static_cast<IKeyValuePair*>(this)},
            {&IID_IKeyValuePair, static_cast<IKeyValuePair*>(this)},
        };
        return finish_query(this, iid, result, entries, std::size(entries));
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return add_ref(); }
    ULONG STDMETHODCALLTYPE Release() override {
        if (release()) { delete this; return 0; }
        return static_cast<ULONG>(refs.load());
    }
    HRESULT STDMETHODCALLTYPE GetIids(ULONG* count, IID** values) override { return get_iids<KeyValuePairImpl>({IID_IKeyValuePair}, count, values); }
    HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING* value) override { *value = to_hstring(L"Windows.Foundation.Collections.KeyValuePair"); return *value ? S_OK : E_OUTOFMEMORY; }
    HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel* value) override { *value = BASE_TRUST; return S_OK; }
    HRESULT STDMETHODCALLTYPE get_Key(HSTRING* value) override { *value = to_hstring(key); return *value ? S_OK : E_OUTOFMEMORY; }
    HRESULT STDMETHODCALLTYPE get_Value(IJsonValue** value) override { *value = wrap_value(value_node); return S_OK; }
};

struct VectorIteratorImpl final : RefCounted, IIteratorValue {
    std::vector<NodePtr> items;
    size_t index = 0;
    explicit VectorIteratorImpl(std::vector<NodePtr> values) : items(std::move(values)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        const std::pair<const GUID*, void*> entries[] = {
            {&IID_IUnknown, static_cast<IIteratorValue*>(this)},
            {&IID_IInspectable, static_cast<IIteratorValue*>(this)},
            {&IID_IIteratorValue, static_cast<IIteratorValue*>(this)},
        };
        return finish_query(this, iid, result, entries, std::size(entries));
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return add_ref(); }
    ULONG STDMETHODCALLTYPE Release() override {
        if (release()) { delete this; return 0; }
        return static_cast<ULONG>(refs.load());
    }
    HRESULT STDMETHODCALLTYPE GetIids(ULONG* count, IID** values) override { return get_iids<VectorIteratorImpl>({IID_IIteratorValue}, count, values); }
    HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING* value) override { *value = to_hstring(L"Windows.Foundation.Collections.Iterator"); return *value ? S_OK : E_OUTOFMEMORY; }
    HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel* value) override { *value = BASE_TRUST; return S_OK; }
    HRESULT STDMETHODCALLTYPE get_Current(IJsonValue** current) override {
        if (index >= items.size()) return E_JSON;
        *current = wrap_value(items[index]);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_HasCurrent(boolean* value) override { *value = index < items.size() ? TRUE : FALSE; return S_OK; }
    HRESULT STDMETHODCALLTYPE MoveNext(boolean* result) override {
        if (index < items.size()) ++index;
        *result = index < items.size() ? TRUE : FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetMany(UINT32 capacity, IJsonValue** items_out, UINT32* return_value) override {
        UINT32 count = 0;
        while (index < items.size() && count < capacity) {
            items_out[count] = wrap_value(items[index++]);
            ++count;
        }
        *return_value = count;
        return S_OK;
    }
};

struct MapIteratorImpl final : RefCounted, IIteratorPair {
    std::vector<std::pair<std::wstring, NodePtr>> items;
    size_t index = 0;
    explicit MapIteratorImpl(std::vector<std::pair<std::wstring, NodePtr>> values) : items(std::move(values)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        const std::pair<const GUID*, void*> entries[] = {
            {&IID_IUnknown, static_cast<IIteratorPair*>(this)},
            {&IID_IInspectable, static_cast<IIteratorPair*>(this)},
            {&IID_IIteratorPair, static_cast<IIteratorPair*>(this)},
        };
        return finish_query(this, iid, result, entries, std::size(entries));
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return add_ref(); }
    ULONG STDMETHODCALLTYPE Release() override {
        if (release()) { delete this; return 0; }
        return static_cast<ULONG>(refs.load());
    }
    HRESULT STDMETHODCALLTYPE GetIids(ULONG* count, IID** values) override { return get_iids<MapIteratorImpl>({IID_IIteratorPair}, count, values); }
    HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING* value) override { *value = to_hstring(L"Windows.Foundation.Collections.Iterator"); return *value ? S_OK : E_OUTOFMEMORY; }
    HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel* value) override { *value = BASE_TRUST; return S_OK; }
    HRESULT STDMETHODCALLTYPE get_Current(IInspectable** current) override {
        if (index >= items.size()) return E_JSON;
        *current = reinterpret_cast<IInspectable*>(new KeyValuePairImpl(items[index].first, items[index].second));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_HasCurrent(boolean* value) override { *value = index < items.size() ? TRUE : FALSE; return S_OK; }
    HRESULT STDMETHODCALLTYPE MoveNext(boolean* result) override {
        if (index < items.size()) ++index;
        *result = index < items.size() ? TRUE : FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetMany(UINT32 capacity, IInspectable** items_out, UINT32* return_value) override {
        UINT32 count = 0;
        while (index < items.size() && count < capacity) {
            items_out[count] = reinterpret_cast<IInspectable*>(new KeyValuePairImpl(items[index].first, items[index].second));
            ++index;
            ++count;
        }
        *return_value = count;
        return S_OK;
    }
};

struct ObjectImpl final : RefCounted, IJsonValue, IJsonObject, IJsonObjectWithDefaultValues, IMap, IIterablePair, IStringable, INodeAccess {
    NodePtr node;
    explicit ObjectImpl(NodePtr value) : node(std::move(value)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        const std::pair<const GUID*, void*> entries[] = {
            {&IID_IUnknown, static_cast<IJsonValue*>(this)},
            {&IID_IInspectable, static_cast<IJsonValue*>(this)},
            {&IID_IJsonValue, static_cast<IJsonValue*>(this)},
            {&IID_IJsonObject, static_cast<IJsonObject*>(this)},
            {&IID_IJsonObjectWithDefaultValues, static_cast<IJsonObjectWithDefaultValues*>(this)},
            {&IID_IMap, static_cast<IMap*>(this)},
            {&IID_IIterablePair, static_cast<IIterablePair*>(this)},
            {&IID_IStringable, static_cast<IStringable*>(this)},
            {&IID_INodeAccess, static_cast<INodeAccess*>(this)},
        };
        return finish_query(this, iid, result, entries, std::size(entries));
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return add_ref(); }
    ULONG STDMETHODCALLTYPE Release() override {
        if (release()) { delete this; return 0; }
        return static_cast<ULONG>(refs.load());
    }
    HRESULT STDMETHODCALLTYPE GetIids(ULONG* count, IID** values) override {
        return get_iids<ObjectImpl>({IID_IJsonValue, IID_IJsonObject, IID_IJsonObjectWithDefaultValues, IID_IMap, IID_IIterablePair, IID_IStringable}, count, values);
    }
    HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING* value) override { *value = to_hstring(L"Windows.Data.Json.JsonObject"); return *value ? S_OK : E_OUTOFMEMORY; }
    HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel* value) override { *value = BASE_TRUST; return S_OK; }
    NodePtr STDMETHODCALLTYPE Node() override { return node; }

    HRESULT STDMETHODCALLTYPE get_ValueType(JsonValueType* value) override { *value = JsonValueType::Object; return S_OK; }
    HRESULT STDMETHODCALLTYPE Stringify(HSTRING* value) override { *value = to_hstring(stringify(*node)); return *value ? S_OK : E_OUTOFMEMORY; }
    HRESULT STDMETHODCALLTYPE ToString(HSTRING* value) override { return Stringify(value); }
    HRESULT STDMETHODCALLTYPE GetString(HSTRING* value) override { (void)value; return E_JSON; }
    HRESULT STDMETHODCALLTYPE GetNumber(double* value) override { (void)value; return E_JSON; }
    HRESULT STDMETHODCALLTYPE GetBoolean(boolean* value) override { (void)value; return E_JSON; }
    HRESULT STDMETHODCALLTYPE GetArray(IInspectable** value) override { (void)value; return E_JSON; }
    HRESULT STDMETHODCALLTYPE GetObject(IInspectable** value) override { *value = reinterpret_cast<IInspectable*>(wrap_object(node)); return S_OK; }

    const NodePtr* member(HSTRING name) const { return find_member(*node, to_wstring(name)); }

    HRESULT STDMETHODCALLTYPE GetNamedValue(HSTRING name, IJsonValue** value) override {
        const auto* found = member(name);
        if (!found) return E_JSON;
        *value = wrap_value(*found);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetNamedValue(HSTRING name, IJsonValue* value) override {
        set_member(*node, to_wstring(name), node_of(value));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetNamedObject(HSTRING name, IInspectable** value) override {
        const auto* found = member(name);
        if (!found || (*found)->type != Node::Type::Object) return E_JSON;
        *value = reinterpret_cast<IInspectable*>(wrap_object(*found));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetNamedArray(HSTRING name, IInspectable** value) override {
        const auto* found = member(name);
        if (!found || (*found)->type != Node::Type::Array) return E_JSON;
        *value = reinterpret_cast<IInspectable*>(wrap_array(*found));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetNamedString(HSTRING name, HSTRING* value) override {
        const auto* found = member(name);
        if (!found || (*found)->type != Node::Type::String) return E_JSON;
        *value = to_hstring((*found)->str);
        return *value ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE GetNamedNumber(HSTRING name, double* value) override {
        const auto* found = member(name);
        if (!found || (*found)->type != Node::Type::Number) return E_JSON;
        *value = (*found)->number;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetNamedBoolean(HSTRING name, boolean* value) override {
        const auto* found = member(name);
        if (!found || (*found)->type != Node::Type::Boolean) return E_JSON;
        *value = (*found)->boolean ? TRUE : FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetNamedValueOrDefault(HSTRING name, IJsonValue* default_value, IJsonValue** value) override {
        const auto* found = member(name);
        if (!found) {
            if (default_value) default_value->AddRef();
            *value = default_value;
            return S_OK;
        }
        *value = wrap_value(*found);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetNamedObjectOrDefault(HSTRING name, IInspectable* default_value, IInspectable** value) override {
        const auto* found = member(name);
        if (!found || (*found)->type != Node::Type::Object) {
            if (default_value) default_value->AddRef();
            *value = default_value;
            return S_OK;
        }
        *value = reinterpret_cast<IInspectable*>(wrap_object(*found));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetNamedStringOrDefault(HSTRING name, HSTRING default_value, HSTRING* value) override {
        const auto* found = member(name);
        if (!found || (*found)->type != Node::Type::String) {
            *value = default_value;
            if (combase().create_string && default_value)
                combase().create_string(to_wstring(default_value).data(), static_cast<UINT32>(to_wstring(default_value).size()), value);
            return S_OK;
        }
        *value = to_hstring((*found)->str);
        return *value ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE GetNamedArrayOrDefault(HSTRING name, IInspectable* default_value, IInspectable** value) override {
        const auto* found = member(name);
        if (!found || (*found)->type != Node::Type::Array) {
            if (default_value) default_value->AddRef();
            *value = default_value;
            return S_OK;
        }
        *value = reinterpret_cast<IInspectable*>(wrap_array(*found));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetNamedNumberOrDefault(HSTRING name, double default_value, double* value) override {
        const auto* found = member(name);
        *value = found && (*found)->type == Node::Type::Number ? (*found)->number : default_value;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetNamedBooleanOrDefault(HSTRING name, boolean default_value, boolean* value) override {
        const auto* found = member(name);
        *value = found && (*found)->type == Node::Type::Boolean ? ((*found)->boolean ? TRUE : FALSE) : default_value;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Lookup(HSTRING key, IJsonValue** value) override { return GetNamedValue(key, value); }
    HRESULT STDMETHODCALLTYPE get_Size(UINT32* value) override { *value = static_cast<UINT32>(node->members.size()); return S_OK; }
    HRESULT STDMETHODCALLTYPE HasKey(HSTRING key, boolean* result) override { *result = member(key) ? TRUE : FALSE; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetView(IInspectable** value) override { *value = reinterpret_cast<IInspectable*>(new MapViewImpl(node)); return S_OK; }
    HRESULT STDMETHODCALLTYPE Insert(HSTRING key, IJsonValue* value, boolean* inserted) override {
        const std::wstring name = to_wstring(key);
        const bool is_new = find_member(*node, name) == nullptr;
        set_member(*node, name, node_of(value));
        if (inserted) *inserted = is_new ? TRUE : FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Remove(HSTRING key) override {
        const std::wstring name = to_wstring(key);
        auto& members = node->members;
        for (size_t i = 0; i < members.size(); ++i) {
            if (members[i].first == name) {
                members.erase(members.begin() + static_cast<long>(i));
                break;
            }
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Clear() override { node->members.clear(); return S_OK; }
    HRESULT STDMETHODCALLTYPE First(IInspectable** iterator) override {
        *iterator = reinterpret_cast<IInspectable*>(new MapIteratorImpl(node->members));
        return S_OK;
    }
};

struct ArrayImpl final : RefCounted, IJsonValue, IJsonArray, IVector, IIterableValue, IStringable, INodeAccess {
    NodePtr node;
    explicit ArrayImpl(NodePtr value) : node(std::move(value)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        const std::pair<const GUID*, void*> entries[] = {
            {&IID_IUnknown, static_cast<IJsonValue*>(this)},
            {&IID_IInspectable, static_cast<IJsonValue*>(this)},
            {&IID_IJsonValue, static_cast<IJsonValue*>(this)},
            {&IID_IJsonArray, static_cast<IJsonArray*>(this)},
            {&IID_IVector, static_cast<IVector*>(this)},
            {&IID_IIterableValue, static_cast<IIterableValue*>(this)},
            {&IID_IStringable, static_cast<IStringable*>(this)},
            {&IID_INodeAccess, static_cast<INodeAccess*>(this)},
        };
        return finish_query(this, iid, result, entries, std::size(entries));
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return add_ref(); }
    ULONG STDMETHODCALLTYPE Release() override {
        if (release()) { delete this; return 0; }
        return static_cast<ULONG>(refs.load());
    }
    HRESULT STDMETHODCALLTYPE GetIids(ULONG* count, IID** values) override {
        return get_iids<ArrayImpl>({IID_IJsonValue, IID_IJsonArray, IID_IVector, IID_IIterableValue, IID_IStringable}, count, values);
    }
    HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING* value) override { *value = to_hstring(L"Windows.Data.Json.JsonArray"); return *value ? S_OK : E_OUTOFMEMORY; }
    HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel* value) override { *value = BASE_TRUST; return S_OK; }
    NodePtr STDMETHODCALLTYPE Node() override { return node; }

    HRESULT STDMETHODCALLTYPE get_ValueType(JsonValueType* value) override { *value = JsonValueType::Array; return S_OK; }
    HRESULT STDMETHODCALLTYPE Stringify(HSTRING* value) override { *value = to_hstring(stringify(*node)); return *value ? S_OK : E_OUTOFMEMORY; }
    HRESULT STDMETHODCALLTYPE ToString(HSTRING* value) override { return Stringify(value); }
    HRESULT STDMETHODCALLTYPE GetString(HSTRING* value) override { (void)value; return E_JSON; }
    HRESULT STDMETHODCALLTYPE GetNumber(double* value) override { (void)value; return E_JSON; }
    HRESULT STDMETHODCALLTYPE GetBoolean(boolean* value) override { (void)value; return E_JSON; }
    HRESULT STDMETHODCALLTYPE GetArray(IInspectable** value) override { *value = reinterpret_cast<IInspectable*>(wrap_array(node)); return S_OK; }
    HRESULT STDMETHODCALLTYPE GetObject(IInspectable** value) override { (void)value; return E_JSON; }

    const NodePtr* item(UINT32 index) const {
        return index < node->items.size() ? &node->items[index] : nullptr;
    }
    HRESULT STDMETHODCALLTYPE GetObjectAt(UINT32 index, IInspectable** value) override {
        const auto* found = item(index);
        if (!found || (*found)->type != Node::Type::Object) return E_JSON;
        *value = reinterpret_cast<IInspectable*>(wrap_object(*found));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetArrayAt(UINT32 index, IInspectable** value) override {
        const auto* found = item(index);
        if (!found || (*found)->type != Node::Type::Array) return E_JSON;
        *value = reinterpret_cast<IInspectable*>(wrap_array(*found));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStringAt(UINT32 index, HSTRING* value) override {
        const auto* found = item(index);
        if (!found || (*found)->type != Node::Type::String) return E_JSON;
        *value = to_hstring((*found)->str);
        return *value ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE GetNumberAt(UINT32 index, double* value) override {
        const auto* found = item(index);
        if (!found || (*found)->type != Node::Type::Number) return E_JSON;
        *value = (*found)->number;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetBooleanAt(UINT32 index, boolean* value) override {
        const auto* found = item(index);
        if (!found || (*found)->type != Node::Type::Boolean) return E_JSON;
        *value = (*found)->boolean ? TRUE : FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetAt(UINT32 index, IJsonValue** value) override {
        const auto* found = item(index);
        if (!found) return E_JSON;
        *value = wrap_value(*found);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_Size(UINT32* value) override { *value = static_cast<UINT32>(node->items.size()); return S_OK; }
    HRESULT STDMETHODCALLTYPE GetView(IInspectable** value) override { *value = reinterpret_cast<IInspectable*>(new VectorViewImpl(node)); return S_OK; }
    HRESULT STDMETHODCALLTYPE IndexOf(IJsonValue* value, UINT32* index, boolean* found) override {
        const NodePtr wanted = node_of(value);
        *found = FALSE;
        *index = 0;
        for (size_t i = 0; i < node->items.size(); ++i) {
            if (node->items[i] == wanted) {
                *index = static_cast<UINT32>(i);
                *found = TRUE;
                break;
            }
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetAt(UINT32 index, IJsonValue* value) override {
        if (index >= node->items.size()) return E_JSON;
        node->items[index] = node_of(value);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE InsertAt(UINT32 index, IJsonValue* value) override {
        if (index > node->items.size()) return E_JSON;
        node->items.insert(node->items.begin() + static_cast<long>(index), node_of(value));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE RemoveAt(UINT32 index) override {
        if (index >= node->items.size()) return E_JSON;
        node->items.erase(node->items.begin() + static_cast<long>(index));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Append(IJsonValue* value) override {
        node->items.push_back(node_of(value));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE RemoveAtEnd() override {
        if (node->items.empty()) return E_JSON;
        node->items.pop_back();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Clear() override { node->items.clear(); return S_OK; }
    HRESULT STDMETHODCALLTYPE GetMany(UINT32 start_index, UINT32 capacity, IJsonValue** items, UINT32* return_value) override {
        UINT32 count = 0;
        while (start_index + count < node->items.size() && count < capacity) {
            items[count] = wrap_value(node->items[start_index + count]);
            ++count;
        }
        *return_value = count;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ReplaceAll(UINT32 count, IJsonValue** items) override {
        node->items.clear();
        for (UINT32 i = 0; i < count; ++i) node->items.push_back(node_of(items[i]));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE First(IInspectable** iterator) override {
        *iterator = reinterpret_cast<IInspectable*>(new VectorIteratorImpl(node->items));
        return S_OK;
    }
};

IJsonValue* wrap_value(const NodePtr& node) {
    switch (node->type) {
    case Node::Type::Object: return static_cast<IJsonValue*>(new ObjectImpl(node));
    case Node::Type::Array: return static_cast<IJsonValue*>(new ArrayImpl(node));
    default: return new ValueImpl(node);
    }
}
IJsonObject* wrap_object(const NodePtr& node) { return new ObjectImpl(node); }
IJsonArray* wrap_array(const NodePtr& node) { return new ArrayImpl(node); }

// --------------------------------------------------------------------------- factories

HRESULT parse_to(HSTRING input, NodePtr& node) {
    return parse_json(to_wstring(input), node) ? S_OK : E_JSON;
}

struct ValueFactory final : RefCounted, IJsonValueStatics, IJsonValueStatics2, IActivationFactory {
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        const std::pair<const GUID*, void*> entries[] = {
            {&IID_IUnknown, static_cast<IJsonValueStatics*>(this)},
            {&IID_IInspectable, static_cast<IJsonValueStatics*>(this)},
            {&IID_IJsonValueStatics, static_cast<IJsonValueStatics*>(this)},
            {&IID_IJsonValueStatics2, static_cast<IJsonValueStatics2*>(this)},
            {&IID_IActivationFactory, static_cast<IActivationFactory*>(this)},
        };
        return finish_query(this, iid, result, entries, std::size(entries));
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return add_ref(); }
    ULONG STDMETHODCALLTYPE Release() override {
        if (release()) { delete this; return 0; }
        return static_cast<ULONG>(refs.load());
    }
    HRESULT STDMETHODCALLTYPE GetIids(ULONG* count, IID** values) override { return get_iids<ValueFactory>({IID_IJsonValueStatics, IID_IJsonValueStatics2, IID_IActivationFactory}, count, values); }
    HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING* value) override { *value = to_hstring(L"Windows.Data.Json.JsonValue"); return *value ? S_OK : E_OUTOFMEMORY; }
    HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel* value) override { *value = BASE_TRUST; return S_OK; }
    HRESULT STDMETHODCALLTYPE ActivateInstance(IInspectable** instance) override {
        *instance = reinterpret_cast<IInspectable*>(new ValueImpl(make_node(Node::Type::Null)));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Parse(HSTRING input, IJsonValue** value) override {
        NodePtr node;
        const HRESULT hr = parse_to(input, node);
        if (FAILED(hr)) return hr;
        *value = wrap_value(node);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE TryParse(HSTRING input, IJsonValue** result, boolean* succeeded) override {
        NodePtr node;
        const bool ok = parse_json(to_wstring(input), node);
        *succeeded = ok ? TRUE : FALSE;
        *result = ok ? wrap_value(node) : nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateBooleanValue(boolean input, IJsonValue** value) override {
        auto node = make_node(Node::Type::Boolean);
        node->boolean = input != FALSE;
        *value = new ValueImpl(node);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateNumberValue(double input, IJsonValue** value) override {
        auto node = make_node(Node::Type::Number);
        node->number = input;
        *value = new ValueImpl(node);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateStringValue(HSTRING input, IJsonValue** value) override {
        auto node = make_node(Node::Type::String);
        node->str = to_wstring(input);
        *value = new ValueImpl(node);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateNullValue(IJsonValue** value) override {
        *value = new ValueImpl(make_node(Node::Type::Null));
        return S_OK;
    }
};

struct ObjectFactory final : RefCounted, IJsonObjectStatics, IJsonValueStatics, IActivationFactory {
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        const std::pair<const GUID*, void*> entries[] = {
            {&IID_IUnknown, static_cast<IJsonObjectStatics*>(this)},
            {&IID_IInspectable, static_cast<IJsonObjectStatics*>(this)},
            {&IID_IJsonObjectStatics, static_cast<IJsonObjectStatics*>(this)},
            {&IID_IJsonValueStatics, static_cast<IJsonValueStatics*>(this)},
            {&IID_IActivationFactory, static_cast<IActivationFactory*>(this)},
        };
        return finish_query(this, iid, result, entries, std::size(entries));
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return add_ref(); }
    ULONG STDMETHODCALLTYPE Release() override {
        if (release()) { delete this; return 0; }
        return static_cast<ULONG>(refs.load());
    }
    HRESULT STDMETHODCALLTYPE GetIids(ULONG* count, IID** values) override { return get_iids<ObjectFactory>({IID_IJsonObjectStatics, IID_IJsonValueStatics, IID_IActivationFactory}, count, values); }
    HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING* value) override { *value = to_hstring(L"Windows.Data.Json.JsonObject"); return *value ? S_OK : E_OUTOFMEMORY; }
    HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel* value) override { *value = BASE_TRUST; return S_OK; }
    HRESULT STDMETHODCALLTYPE ActivateInstance(IInspectable** instance) override {
        *instance = reinterpret_cast<IInspectable*>(wrap_object(make_node(Node::Type::Object)));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Parse(HSTRING input, IInspectable** value) override {
        NodePtr node;
        if (FAILED(parse_to(input, node)) || node->type != Node::Type::Object) return E_JSON;
        *value = reinterpret_cast<IInspectable*>(wrap_object(node));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE TryParse(HSTRING input, IInspectable** result, boolean* succeeded) override {
        NodePtr node;
        const bool ok = parse_json(to_wstring(input), node) && node->type == Node::Type::Object;
        *succeeded = ok ? TRUE : FALSE;
        *result = ok ? reinterpret_cast<IInspectable*>(wrap_object(node)) : nullptr;
        return S_OK;
    }
    // IJsonValueStatics, delegating value creation to a shared helper instance.
    HRESULT STDMETHODCALLTYPE Parse(HSTRING input, IJsonValue** value) override {
        NodePtr node;
        const HRESULT hr = parse_to(input, node);
        if (FAILED(hr)) return hr;
        *value = wrap_value(node);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE TryParse(HSTRING input, IJsonValue** result, boolean* succeeded) override {
        NodePtr node;
        const bool ok = parse_json(to_wstring(input), node);
        *succeeded = ok ? TRUE : FALSE;
        *result = ok ? wrap_value(node) : nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateBooleanValue(boolean input, IJsonValue** value) override {
        auto node = make_node(Node::Type::Boolean);
        node->boolean = input != FALSE;
        *value = new ValueImpl(node);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateNumberValue(double input, IJsonValue** value) override {
        auto node = make_node(Node::Type::Number);
        node->number = input;
        *value = new ValueImpl(node);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateStringValue(HSTRING input, IJsonValue** value) override {
        auto node = make_node(Node::Type::String);
        node->str = to_wstring(input);
        *value = new ValueImpl(node);
        return S_OK;
    }
};

struct ArrayFactory final : RefCounted, IJsonArrayStatics, IJsonValueStatics, IActivationFactory {
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        const std::pair<const GUID*, void*> entries[] = {
            {&IID_IUnknown, static_cast<IJsonArrayStatics*>(this)},
            {&IID_IInspectable, static_cast<IJsonArrayStatics*>(this)},
            {&IID_IJsonArrayStatics, static_cast<IJsonArrayStatics*>(this)},
            {&IID_IJsonValueStatics, static_cast<IJsonValueStatics*>(this)},
            {&IID_IActivationFactory, static_cast<IActivationFactory*>(this)},
        };
        return finish_query(this, iid, result, entries, std::size(entries));
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return add_ref(); }
    ULONG STDMETHODCALLTYPE Release() override {
        if (release()) { delete this; return 0; }
        return static_cast<ULONG>(refs.load());
    }
    HRESULT STDMETHODCALLTYPE GetIids(ULONG* count, IID** values) override { return get_iids<ArrayFactory>({IID_IJsonArrayStatics, IID_IJsonValueStatics, IID_IActivationFactory}, count, values); }
    HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING* value) override { *value = to_hstring(L"Windows.Data.Json.JsonArray"); return *value ? S_OK : E_OUTOFMEMORY; }
    HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel* value) override { *value = BASE_TRUST; return S_OK; }
    HRESULT STDMETHODCALLTYPE ActivateInstance(IInspectable** instance) override {
        *instance = reinterpret_cast<IInspectable*>(wrap_array(make_node(Node::Type::Array)));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Parse(HSTRING input, IInspectable** value) override {
        NodePtr node;
        if (FAILED(parse_to(input, node)) || node->type != Node::Type::Array) return E_JSON;
        *value = reinterpret_cast<IInspectable*>(wrap_array(node));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE TryParse(HSTRING input, IInspectable** result, boolean* succeeded) override {
        NodePtr node;
        const bool ok = parse_json(to_wstring(input), node) && node->type == Node::Type::Array;
        *succeeded = ok ? TRUE : FALSE;
        *result = ok ? reinterpret_cast<IInspectable*>(wrap_array(node)) : nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Parse(HSTRING input, IJsonValue** value) override {
        NodePtr node;
        const HRESULT hr = parse_to(input, node);
        if (FAILED(hr)) return hr;
        *value = wrap_value(node);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE TryParse(HSTRING input, IJsonValue** result, boolean* succeeded) override {
        NodePtr node;
        const bool ok = parse_json(to_wstring(input), node);
        *succeeded = ok ? TRUE : FALSE;
        *result = ok ? wrap_value(node) : nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateBooleanValue(boolean input, IJsonValue** value) override {
        auto node = make_node(Node::Type::Boolean);
        node->boolean = input != FALSE;
        *value = new ValueImpl(node);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateNumberValue(double input, IJsonValue** value) override {
        auto node = make_node(Node::Type::Number);
        node->number = input;
        *value = new ValueImpl(node);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateStringValue(HSTRING input, IJsonValue** value) override {
        auto node = make_node(Node::Type::String);
        node->str = to_wstring(input);
        *value = new ValueImpl(node);
        return S_OK;
    }
};

} // namespace

extern "C" __declspec(dllexport) HRESULT STDMETHODCALLTYPE DllGetActivationFactory(HSTRING class_name, IInspectable** factory) {
    const std::wstring name = to_wstring(class_name);
    IInspectable* created = nullptr;
    if (name == L"Windows.Data.Json.JsonValue") created = static_cast<IJsonValueStatics*>(new ValueFactory());
    else if (name == L"Windows.Data.Json.JsonObject") created = static_cast<IJsonObjectStatics*>(new ObjectFactory());
    else if (name == L"Windows.Data.Json.JsonArray") created = static_cast<IJsonArrayStatics*>(new ArrayFactory());
    else return REGDB_E_CLASSNOTREG;
    const HRESULT result = created->QueryInterface(IID_IInspectable, reinterpret_cast<void**>(factory));
    created->Release();
    return result;
}

extern "C" __declspec(dllexport) HRESULT STDMETHODCALLTYPE DllCanUnloadNow() {
    return S_FALSE;
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(reinterpret_cast<HMODULE>(module));
    return TRUE;
}
