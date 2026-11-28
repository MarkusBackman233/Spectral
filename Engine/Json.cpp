#include "Json.h"
#include <fstream>
#include <iostream>
#include <sstream>

Json Json::ParseFile(const std::filesystem::path& path)
{
    std::ifstream f(path);
    bool error = false;
    if (!f)
    {
        std::cerr << "Error opening file! " << path << std::endl;
        error = true;
    }
    std::string data = std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    f.close();

    size_t index = 0;
    Json json = ParseValue(data, index);
    json.m_hasError = error;
    return std::move(json);
}

void Json::Serialize(const Json& json, const std::filesystem::path& path)
{

    std::ofstream outFile(path);
    if (outFile.is_open()) 
    {
        outFile << json.JsonToString(0);
        outFile.close();
    }
    else 
    {
        std::cerr << "Failed to open file for writing!" << std::endl;
    }
}

std::string Json::JsonToString(int indent) const
{
    const std::string indentA(indent * 4, ' ');
    const std::string innerIndentA((indent + 1) * 4, ' ');


    if (std::holds_alternative<std::string>(m_value))
    {
        // Quotes, backslashes (Windows paths) and control characters would break the file
        std::string escaped = "\"";
        for (const char c : AsString())
        {
            switch (c)
            {
            case '\"': escaped += "\\\""; break;
            case '\\': escaped += "\\\\"; break;
            case '\n': escaped += "\\n"; break;
            case '\r': escaped += "\\r"; break;
            case '\t': escaped += "\\t"; break;
            default:   escaped += c; break;
            }
        }
        return escaped + "\"";
    }
    if (std::holds_alternative<float>(m_value)) 
    {
        return std::to_string(AsFloat());
    }        
    if (std::holds_alternative<int>(m_value)) 
    {
        return std::to_string(AsInt());
    }    
    if (std::holds_alternative<bool>(m_value)) 
    {
        return AsBool() ? "true" : "false";
    }       
    if (std::holds_alternative<Array>(m_value)) 
    {
        std::ostringstream stream{};
        stream << "[\n";

        bool isFirst = true;

        for (auto& json : AsArray())
        {
            if (isFirst)
            {
                isFirst = false;
            }
            else
            {
                stream << ",\n";
            }
            stream << innerIndentA  << json.JsonToString(indent + 1);
        }
        stream << "\n";

        stream << indentA << "]";
        return stream.str();
    }    
    if (std::holds_alternative<Object>(m_value)) 
    {
        std::ostringstream stream{};
        stream <<"{\n";

        bool isFirst = true;

        for (auto& [key, json] : AsObject())
        {
            if (isFirst)
            {
                isFirst = false;
            }
            else
            {
                stream << ",\n";
            }
            stream << innerIndentA << "\"" << key << "\": " << json.JsonToString(indent + 1);
        }
        stream << "\n";

        stream << indentA <<"}";
        return stream.str();
    }
    return "";
}

Json Json::ParseString(const std::string& string)
{
    size_t index = 0;
    return std::move(ParseValue(string, index));
}

void Json::SkipWhitespace(const std::string& file, size_t& index)
{
    while (index < file.size() && std::isspace(file[index])) 
    {
        ++index;
    }
}

Json Json::ParseValue(const std::string& file, size_t& index, bool asArray /* = false*/)
{
    Object object;
    Array array;

    auto AddItem = [&](const std::string& key, const Json& json)
    {
        if (asArray)
        {
            array.push_back(json);
        }
        else
        {
            object.try_emplace(key, json);
        }
    };


    while (true)
    {
        std::string key;
        if (asArray)
        {
            SkipWhitespace(file, index);
            if (file[index] == ']')
            {
                break;
            }

            index++;
            SkipWhitespace(file, index);
            if (file[index] == ']')
            {
                break;
            }
        }
        else
        {
            key = GetNextKey(file, index);
            if (key == "null")
            {
                break;
            }
            SkipWhitespace(file, index);
            index++; // skip the ":"
            SkipWhitespace(file, index);
        }

        switch (file[index])
        {
        case '{':
            AddItem(key, ParseValue(file, index));
            break;
        case '\"':
            AddItem(key, GetNextKey(file, index));
            break;        
        case '[':
            AddItem(key, ParseValue(file, index, true));
            break;
        default:

            if (file.substr(index, 4) == "null") 
            {
                index += 4;
            }
            else if (file.substr(index, 4) == "true")
            {
                AddItem(key, Json(true));
                index += 4;
            }            
            else if (file.substr(index, 5) == "false")
            {
                AddItem(key, Json(false));
                index += 5;
            }
            else
            { // if it is not any of the before its a number
                for (size_t i = index; i < file.size(); i++)
                {
                    char ch = file[i];

                    // Exponents too (1e-05), other tools write small numbers that way
                    if (isdigit(ch) == false && ch != '.' && ch != '-' && ch != '+' && ch != 'e' && ch != 'E')
                    {
                        std::string contents(file.data() + index, i - index );
                        if (contents.find_first_of(".eE") == std::string::npos) // if its an int not a float
                        {
                            index = i;
                            AddItem(key, Json(std::stoi(contents)));
                            break;
                        }
                        index = i;
                        AddItem(key, Json(std::stof(contents)));
                        break;
                    }
                }
            }
            break;
        }
    }

    if (asArray)
    {
        return Json(array);
    }

    return Json(object);
}

std::string Json::GetNextKey(const std::string& file, size_t& index)
{
    size_t startIndex = std::string::npos;
    for (size_t i = index; i < file.size(); i++)
    {
        const bool inString = startIndex != std::string::npos;
        if (!inString && file[i] == '}')
        {
            index = i + 1;
            return "null";
        }
        if (inString && file[i] == '\\')
        {
            i++; // an escaped character, \" does not end the string
            continue;
        }
        if (file[i] != '\"')
        {
            continue;
        }
        if (startIndex == std::string::npos)
        {
            startIndex = i;
            continue;
        }
        // The closing quote, escaped characters (\" \\ \n...) are turned back into what they stand for
        std::string contents;
        for (size_t c = startIndex + 1; c < i; c++)
        {
            if (file[c] == '\\' && c + 1 < i)
            {
                c++;
                switch (file[c])
                {
                case 'n': contents += '\n'; break;
                case 'r': contents += '\r'; break;
                case 't': contents += '\t'; break;
                default:  contents += file[c]; break;
                }
                continue;
            }
            contents += file[c];
        }
        index = i + 1;
        return contents;
    }
    return "null";
}

Json Json::operator[](const std::string& key)
{
    return AsObject().find(key)->second;
}

const std::string& Json::AsString() const
{
    return std::get<std::string>(m_value);
}

const Json::Object& Json::AsObject() const
{
    return std::get<Json::Object>(m_value);
}

const Json::Array& Json::AsArray() const
{
    return std::get<Json::Array>(m_value);
}

const float Json::AsFloat() const
{
    return std::get<float>(m_value);
}

const int Json::AsInt() const
{
    return std::get<int>(m_value);
}

const bool Json::AsBool() const
{
    return std::get<bool>(m_value);
}

std::string& Json::AsStringRef()
{
    return std::get<std::string>(m_value);
}

Json::Object& Json::AsObjectRef()
{
    return std::get<Json::Object>(m_value);
}

Json::Array& Json::AsArrayRef()
{
    return std::get<Json::Array>(m_value);
}

float& Json::AsFloatRef()
{
    return std::get<float>(m_value);
}

int& Json::AsIntRef()
{
    return std::get<int>(m_value);
}

bool& Json::AsBoolRef()
{
    return std::get<bool>(m_value);
}

const bool Json::Has(const std::string& key) const
{
    return AsObject().find(key) != AsObject().end();
}

bool Json::HasError() const
{
    return m_hasError;
}

