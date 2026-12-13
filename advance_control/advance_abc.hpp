// advance_abc.hpp — 极小的 AS3 ABC 写入器（DoABC tag 的内容）。
//
// 为什么需要它：GFX 影片里用 `SymbolClass` 只能把**符号**和类名关联起来，
// 但如果影片的 `DoABC` 里没有真正定义这个类，运行时 `ApplicationDomain.
// getDefinition("vise_test…")` 就查不到，重定向也就无从谈起。这里生成的是
// 一堆空类：`vise_test.input_icons.Main_Button_<N>`，都继承影片自己的
// `mx.core.SpriteAsset`（图标影片本来就定义了这个基类）。
//
// 结构和字节布局照抄启动器 vodka（GPL-3.0, crates/larp-formats/src/abc.rs）
// 的实现——它已经被验证能在同一个影片里补类；本文件只保留“空类”这一条路径：
// 没有 slot、没有实例方法、没有 metadata、没有异常表。
//
// 生成结果按 `DoABC` 的 body 格式给出：`u32 flags=1`、`u8 name=""`、ABC 本身。

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace vise_abc {

inline void put_u30(std::vector<std::uint8_t>& out, std::uint32_t value) {
    for (;;) {
        const std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7F);
        value >>= 7;
        if (value == 0) {
            out.push_back(byte);
            return;
        }
        out.push_back(static_cast<std::uint8_t>(byte | 0x80));
    }
}

// AVM2 指令的小拼装器：只保留生成空类需要的几条。
class Code {
public:
    std::vector<std::uint8_t> bytes;

    Code& op(std::uint8_t opcode) {
        bytes.push_back(opcode);
        return *this;
    }
    Code& op_u30(std::uint8_t opcode, std::uint32_t value) {
        bytes.push_back(opcode);
        vise_abc::put_u30(bytes, value);
        return *this;
    }
    Code& getlocal(std::uint8_t index) {
        if (index <= 3) {
            return op(static_cast<std::uint8_t>(0xD0 + index));
        }
        return op_u30(0x62, index);
    }
    Code& pushscope() { return op(0x30); }
    Code& popscope() { return op(0x1D); }
    Code& returnvoid() { return op(0x47); }
    Code& constructsuper(std::uint32_t arguments) { return op_u30(0x49, arguments); }
    Code& getlex(std::uint32_t name) { return op_u30(0x60, name); }
    Code& findpropstrict(std::uint32_t name) { return op_u30(0x5D, name); }
    Code& initproperty(std::uint32_t name) { return op_u30(0x68, name); }
    Code& newclass(std::uint32_t index) { return op_u30(0x58, index); }
};

struct Method {
    std::uint32_t parameters = 0;
    std::uint32_t max_stack = 0;
    std::uint32_t locals = 0;
    std::uint32_t init_scope = 0;
    std::vector<std::uint8_t> code;
};

struct Klass {
    std::uint32_t name = 0;
    std::uint32_t base = 0;
    std::vector<std::uint32_t> ancestry;
    std::uint32_t constructor = 0;
    std::uint32_t class_init = 0;
};

class Writer {
public:
    // 影片里图标类用的祖先链，最外层在前、自己的基类在最后。
    static constexpr const char* kAncestry[][2] = {
        {"", "Object"},
        {"flash.events", "EventDispatcher"},
        {"flash.display", "DisplayObject"},
        {"flash.display", "InteractiveObject"},
        {"flash.display", "DisplayObjectContainer"},
        {"flash.display", "Sprite"},
        {"mx.core", "SpriteAsset"},
    };

    std::uint32_t string_index(const std::string& text) {
        for (std::size_t i = 0; i < strings_.size(); ++i) {
            if (strings_[i] == text) {
                return static_cast<std::uint32_t>(i + 1);
            }
        }
        strings_.push_back(text);
        return static_cast<std::uint32_t>(strings_.size());
    }

    std::uint32_t qname(const std::string& package, const std::string& name) {
        const std::uint32_t package_index = string_index(package);
        const std::uint32_t name_index = string_index(name);
        for (std::size_t i = 0; i < namespaces_.size(); ++i) {
            if (namespaces_[i] == package_index) {
                for (std::size_t j = 0; j < multinames_.size(); ++j) {
                    if (multinames_[j].first == static_cast<std::uint32_t>(i + 1) &&
                        multinames_[j].second == name_index) {
                        return static_cast<std::uint32_t>(j + 1);
                    }
                }
                multinames_.emplace_back(static_cast<std::uint32_t>(i + 1), name_index);
                return static_cast<std::uint32_t>(multinames_.size());
            }
        }
        namespaces_.push_back(package_index);
        multinames_.emplace_back(static_cast<std::uint32_t>(namespaces_.size()), name_index);
        return static_cast<std::uint32_t>(multinames_.size());
    }

    // "package.Name" -> QName；没有包名时返回 0（ABC 池 0 表示空）。
    std::uint32_t class_name(const std::string& full) {
        const std::size_t dot = full.find_last_of('.');
        if (dot == std::string::npos) {
            return 0;
        }
        return qname(full.substr(0, dot), full.substr(dot + 1));
    }

    std::vector<std::uint32_t> ancestry_names() {
        std::vector<std::uint32_t> names;
        names.reserve(7);
        for (const auto& entry : kAncestry) {
            names.push_back(qname(entry[0], entry[1]));
        }
        return names;
    }

    // 定义一个空类：构造器只调 super，类初始化器只 pushscope。
    bool sprite_asset(const std::string& full) {
        // 先把祖先链放进池子，再放类名——和参考实现的池顺序一致。
        const std::vector<std::uint32_t> ancestry = ancestry_names();
        if (ancestry.empty()) {
            return false;
        }
        const std::uint32_t name = class_name(full);
        if (name == 0) {
            return false;
        }
        const std::uint32_t depth = static_cast<std::uint32_t>(ancestry.size());

        // 类初始化器：getlocal0, pushscope, returnvoid；scope 深度 = 祖先数 + 2。
        Method init;
        init.parameters = 0;
        init.max_stack = 1;
        init.locals = 1;
        init.init_scope = depth + 2;
        init.code = Code().getlocal(0).pushscope().returnvoid().bytes;

        // 构造器：getlocal0, pushscope, getlocal0, constructsuper(0), returnvoid。
        Method ctor;
        ctor.parameters = 0;
        ctor.max_stack = 1;
        ctor.locals = 1;
        ctor.init_scope = depth + 3;
        ctor.code = Code()
                        .getlocal(0)
                        .pushscope()
                        .getlocal(0)
                        .constructsuper(0)
                        .returnvoid()
                        .bytes;

        methods_.push_back(init);
        const std::uint32_t class_init = static_cast<std::uint32_t>(methods_.size() - 1);
        methods_.push_back(ctor);
        const std::uint32_t constructor = static_cast<std::uint32_t>(methods_.size() - 1);

        Klass klass;
        klass.name = name;
        klass.base = ancestry.back();
        klass.ancestry = ancestry;
        klass.constructor = constructor;
        klass.class_init = class_init;
        classes_.push_back(klass);
        return true;
    }

    std::vector<std::uint8_t> do_abc() {
        // 每个类一个 script：在全局对象上定义它。
        struct Script {
            std::uint32_t method;
            std::uint32_t depth;
        };
        std::vector<Script> scripts;
        scripts.reserve(classes_.size());
        for (std::size_t index = 0; index < classes_.size(); ++index) {
            const Klass& klass = classes_[index];
            Code code;
            code.getlocal(0);
            code.pushscope();
            code.findpropstrict(klass.name);
            for (const std::uint32_t ancestor : klass.ancestry) {
                code.getlex(ancestor);
                code.pushscope();
            }
            code.getlex(klass.base);
            code.newclass(static_cast<std::uint32_t>(index));
            for (std::size_t i = 0; i < klass.ancestry.size(); ++i) {
                code.popscope();
            }
            code.initproperty(klass.name);
            code.returnvoid();

            Method script;
            script.parameters = 0;
            script.max_stack = 2;
            script.locals = 1;
            script.init_scope = 1;
            script.code = std::move(code.bytes);
            methods_.push_back(script);
            scripts.push_back({static_cast<std::uint32_t>(methods_.size() - 1),
                               static_cast<std::uint32_t>(klass.ancestry.size())});
        }

        std::vector<std::uint8_t> abc;
        // 版本：16.46。
        abc.push_back(16);
        abc.push_back(0);
        abc.push_back(46);
        abc.push_back(0);
        // cpool：没有 int / uint / double。
        abc.push_back(0);
        abc.push_back(0);
        abc.push_back(0);
        put_u30(abc, static_cast<std::uint32_t>(strings_.size() + 1));
        for (const std::string& text : strings_) {
            put_u30(abc, static_cast<std::uint32_t>(text.size()));
            abc.insert(abc.end(), text.begin(), text.end());
        }
        put_u30(abc, static_cast<std::uint32_t>(namespaces_.size() + 1));
        for (const std::uint32_t name : namespaces_) {
            abc.push_back(0x16);
            put_u30(abc, name);
        }
        // 没有 namespace set。
        abc.push_back(0);
        put_u30(abc, static_cast<std::uint32_t>(multinames_.size() + 1));
        for (const auto& entry : multinames_) {
            abc.push_back(0x07);
            put_u30(abc, entry.first);
            put_u30(abc, entry.second);
        }
        put_u30(abc, static_cast<std::uint32_t>(methods_.size()));
        for (const Method& method : methods_) {
            put_u30(abc, method.parameters);
            abc.push_back(0);  // 返回类型不指定
            for (std::uint32_t i = 0; i < method.parameters; ++i) {
                abc.push_back(0);
            }
            abc.push_back(0);  // 方法名
            abc.push_back(0);  // flags
        }
        // 没有 metadata。
        abc.push_back(0);
        // 类实例。
        put_u30(abc, static_cast<std::uint32_t>(classes_.size()));
        for (const Klass& klass : classes_) {
            put_u30(abc, klass.name);
            put_u30(abc, klass.base);
            abc.push_back(0x01);  // sealed
            abc.push_back(0);     // 没有接口
            put_u30(abc, klass.constructor);
            put_u30(abc, 0);  // 没有 slot / 实例方法
        }
        // 类信息（只放初始化器）。
        for (const Klass& klass : classes_) {
            put_u30(abc, klass.class_init);
            abc.push_back(0);
        }
        // script：每个类一个 trait，slot 1。
        put_u30(abc, static_cast<std::uint32_t>(classes_.size()));
        for (std::size_t index = 0; index < classes_.size(); ++index) {
            put_u30(abc, scripts[index].method);
            abc.push_back(1);
            put_u30(abc, classes_[index].name);
            abc.push_back(4);
            abc.push_back(1);
            put_u30(abc, static_cast<std::uint32_t>(index));
        }
        // 方法体。
        put_u30(abc, static_cast<std::uint32_t>(methods_.size()));
        for (std::size_t index = 0; index < methods_.size(); ++index) {
            const Method& method = methods_[index];
            std::uint32_t script_depth = 0;
            bool is_script = false;
            for (const Script& script : scripts) {
                if (script.method == index) {
                    script_depth = script.depth;
                    is_script = true;
                    break;
                }
            }
            const std::uint32_t max_scope =
                is_script ? script_depth + 2 : method.init_scope + 1;
            put_u30(abc, static_cast<std::uint32_t>(index));
            put_u30(abc, method.max_stack);
            put_u30(abc, method.locals);
            put_u30(abc, method.init_scope);
            put_u30(abc, max_scope);
            put_u30(abc, static_cast<std::uint32_t>(method.code.size()));
            abc.insert(abc.end(), method.code.begin(), method.code.end());
            // 没有异常表、没有 trait。
            abc.push_back(0);
            abc.push_back(0);
        }

        // DoABC 的 body：flags = 1，名字为空。
        std::vector<std::uint8_t> body;
        body.push_back(1);
        body.push_back(0);
        body.push_back(0);
        body.push_back(0);
        body.push_back(0);
        body.insert(body.end(), abc.begin(), abc.end());
        return body;
    }

private:
    std::vector<std::string> strings_;
    std::vector<std::uint32_t> namespaces_;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> multinames_;
    std::vector<Method> methods_;
    std::vector<Klass> classes_;
};

}  // namespace vise_abc
