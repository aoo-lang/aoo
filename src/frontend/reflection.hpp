#pragma once

#include <algorithm>
#include <iterator>
#include <optional>
#include <string_view>

namespace AOO::Frontend {
    enum struct ReflectionSpace { Type, Enum, Trait };
    enum struct ReflectionKind { Value, Type, Trait, Pack, Function };
    enum struct HandleKind { Field, Variant, Argument, Parameter, Capture };

    struct ReflectionItem {
        ReflectionSpace space;
        std::string_view name;
        ReflectionKind kind;
        std::string_view produces;
        std::string_view meaning;
    };

    inline constexpr ReflectionItem reflectionItems[] = {
        {ReflectionSpace::Type, "size", ReflectionKind::Value, "usize", "The size in bytes, including padding."},
        {ReflectionSpace::Type, "align", ReflectionKind::Value, "usize", "The alignment in bytes."},
        {ReflectionSpace::Type, "dup_auto", ReflectionKind::Value, "bool", "Whether `dup` is implicit."},
        {ReflectionSpace::Type, "dup_void", ReflectionKind::Value, "bool", "Whether `dup` is disabled."},
        {ReflectionSpace::Type, "needs_destroy", ReflectionKind::Value, "bool", "Whether destroying a value of the type runs code."},
        {ReflectionSpace::Type, "is_named", ReflectionKind::Value, "bool", "Whether the type has a name: it's declared with `type` or `enum`, or it's a built-in type with a name, such as `u8` and `bool`."},
        {ReflectionSpace::Type, "name", ReflectionKind::Value, "u8[auto]", "The name of the type, without its module path, its comptime arguments or its type attributes."},
        {ReflectionSpace::Type, "module", ReflectionKind::Value, "u8[auto]", "The full path of the module that declares the type, such as `\"std:container\"`."},
        {ReflectionSpace::Type, "args", ReflectionKind::Pack, "pack of argument handles", "The comptime arguments of the type in order."},
        {ReflectionSpace::Type, "is_mutable", ReflectionKind::Value, "bool", "Whether the type carries the mutable type attribute `!`."},
        {ReflectionSpace::Type, "is_nullable", ReflectionKind::Value, "bool", "Whether the type carries the nullable type attribute `?`, as `u8*?` does."},
        {ReflectionSpace::Type, "is_array", ReflectionKind::Value, "bool", "Whether the type is an array type."},
        {ReflectionSpace::Type, "is_slice", ReflectionKind::Value, "bool", "Whether the type is a slice type."},
        {ReflectionSpace::Type, "is_pointer", ReflectionKind::Value, "bool", "Whether the type is a pointer type, nullable or not, whose pointee is a type."},
        {ReflectionSpace::Type, "is_enum", ReflectionKind::Value, "bool", "Whether the type is an enum type."},
        {ReflectionSpace::Type, "is_compound", ReflectionKind::Value, "bool", "Whether the type is declared with `type`."},
        {ReflectionSpace::Type, "is_closure", ReflectionKind::Value, "bool", "Whether the type is a closure type, including one without captures such as `[]u64(u64)`."},
        {ReflectionSpace::Type, "is_function", ReflectionKind::Value, "bool", "Whether the type is a function type, such as `u64(u64)`."},
        {ReflectionSpace::Type, "is_iterator", ReflectionKind::Value, "bool", "Whether the type is an iterator type, such as `u32*~>void`."},
        {ReflectionSpace::Type, "is_trait_pointer", ReflectionKind::Value, "bool", "Whether the type is a trait pointer, nullable or not."},
        {ReflectionSpace::Type, "is_range", ReflectionKind::Value, "bool", "Whether the type is a range type, such as `u8..u8` or `usize..=usize`."},
        {ReflectionSpace::Type, "is_inclusive", ReflectionKind::Value, "bool", "Whether the range includes its end, as `T..=T` does."},
        {ReflectionSpace::Type, "ElementType", ReflectionKind::Type, "type", "The element type of an array or a slice, the pointee type of a pointer, or the type of the bounds of a range type, with its type attributes, so `u8![]:type:ElementType` is `u8!`, and for `type Digits = u8..=u8;`, `Digits:type:ElementType` is `u8`."},
        {ReflectionSpace::Type, "len", ReflectionKind::Value, "usize", "The number of elements."},
        {ReflectionSpace::Type, "fields", ReflectionKind::Pack, "pack of field handles", "Every field of the type, including private ones, in declaration order."},
        {ReflectionSpace::Type, "ReturnType", ReflectionKind::Type, "type", "The return type, with its type attributes."},
        {ReflectionSpace::Type, "is_noreturn", ReflectionKind::Value, "bool", "Whether the return type is `^`, as for `[]^()` and `u32*~>^`."},
        {ReflectionSpace::Type, "params", ReflectionKind::Pack, "pack of parameter handles", "The parameters of the signature in order."},
        {ReflectionSpace::Type, "captures", ReflectionKind::Pack, "pack of capture handles", "The captures in the order of the capture list."},
        {ReflectionSpace::Type, "YieldType", ReflectionKind::Type, "type", "The yield type, with its type attributes."},
        {ReflectionSpace::Type, "ElementTrait", ReflectionKind::Trait, "trait", "The trait that the pointer points to, so `Draw!*?:type:ElementTrait` is `Draw`."},
        {ReflectionSpace::Type, "is_element_mutable", ReflectionKind::Value, "bool", "Whether the trait pointer reaches its pointee mutably, as `Draw!*` does."},
        {ReflectionSpace::Enum, "TagType", ReflectionKind::Type, "type", "The tag type, which is `void` for an enum without a tag."},
        {ReflectionSpace::Enum, "variants", ReflectionKind::Pack, "pack of variant handles", "Every variant of the enum, in declaration order."},
        {ReflectionSpace::Enum, "tag_of", ReflectionKind::Function, "function", "Returns the discriminant value of the active variant of the argument."},
        {ReflectionSpace::Trait, "is_named", ReflectionKind::Value, "bool", "Whether the trait is declared with `trait Name`."},
        {ReflectionSpace::Trait, "name", ReflectionKind::Value, "u8[auto]", "The name of the trait, without its module path or its comptime arguments."},
        {ReflectionSpace::Trait, "module", ReflectionKind::Value, "u8[auto]", "The full path of the module that declares the trait, or `\"\"` for the root module."},
        {ReflectionSpace::Trait, "args", ReflectionKind::Pack, "pack of argument handles", "The comptime arguments of the trait in order, like the `args` of a type."},
    };

    struct HandleItem {
        HandleKind handle;
        std::string_view name;
        ReflectionKind kind;
        std::string_view produces;
        std::string_view meaning;
    };

    inline constexpr HandleItem handleItems[] = {
        {HandleKind::Field, "Type", ReflectionKind::Type, "type", "The declared type of the field or field-pack element."},
        {HandleKind::Field, "is_named", ReflectionKind::Value, "bool", "Whether the field has a name."},
        {HandleKind::Field, "name", ReflectionKind::Value, "u8[auto]", "The name of the field."},
        {HandleKind::Field, "index", ReflectionKind::Value, "usize", "The position of the field in declaration order, counting each field-pack element."},
        {HandleKind::Field, "offset", ReflectionKind::Value, "usize", "The distance in bytes from the start of the value to the field."},
        {HandleKind::Field, "is_public", ReflectionKind::Value, "bool", "Whether the field is public."},
        {HandleKind::Field, "has_default", ReflectionKind::Value, "bool", "Whether a value construction may omit this field."},
        {HandleKind::Field, "default_value", ReflectionKind::Value, "field type", "Creates a new value from the field's declared default."},
        {HandleKind::Variant, "tag", ReflectionKind::Value, "enum tag", "The discriminant value of the variant."},
        {HandleKind::Variant, "PayloadType", ReflectionKind::Type, "type", "The payload type of the variant, or void if it has no payload."},
        {HandleKind::Variant, "name", ReflectionKind::Value, "u8[auto]", "The name of the variant."},
        {HandleKind::Argument, "index", ReflectionKind::Value, "usize", "The position of the argument, starting from 0."},
        {HandleKind::Argument, "parameter_index", ReflectionKind::Value, "usize", "The position of the parameter that received the argument, starting from 0."},
        {HandleKind::Argument, "is_type", ReflectionKind::Value, "bool", "Whether the argument is a type, including an enum type."},
        {HandleKind::Argument, "is_trait", ReflectionKind::Value, "bool", "Whether the argument is a trait."},
        {HandleKind::Argument, "is_value", ReflectionKind::Value, "bool", "Whether the argument is a comptime value."},
        {HandleKind::Argument, "Type", ReflectionKind::Type, "type", "The type that was passed."},
        {HandleKind::Argument, "Trait", ReflectionKind::Trait, "trait", "The trait that was passed."},
        {HandleKind::Argument, "value", ReflectionKind::Value, "comptime value", "The value that was passed, of the parameter's type."},
        {HandleKind::Parameter, "Type", ReflectionKind::Type, "type", "The type of the parameter or capture with its type attributes."},
        {HandleKind::Parameter, "index", ReflectionKind::Value, "usize", "The position in the parameter list or the capture list, starting from 0."},
        {HandleKind::Parameter, "is_void_contract", ReflectionKind::Value, "bool", "Whether the parameter has a void contract. False for captures."},
    };

    inline constexpr const HandleItem* reflectionHandleItem(HandleKind kind, std::string_view name) {
        if (kind == HandleKind::Capture) kind = HandleKind::Parameter;
        const auto item = std::ranges::find_if(handleItems, [=](const auto& item) {
            return item.handle == kind && item.name == name;
        });
        return item == std::end(handleItems) ? nullptr : item;
    }

    inline constexpr std::string_view reflectionSpaceName(ReflectionSpace space) {
        switch (space) {
            case ReflectionSpace::Type: return "type";
            case ReflectionSpace::Enum: return "enum";
            case ReflectionSpace::Trait: return "trait";
        }
        return {};
    }

    inline constexpr std::optional<ReflectionSpace> reflectionSpace(std::string_view word) {
        if (word == "type") return ReflectionSpace::Type;
        if (word == "enum") return ReflectionSpace::Enum;
        if (word == "trait") return ReflectionSpace::Trait;
        return {};
    }

    inline constexpr const ReflectionItem* reflectionItem(ReflectionSpace space, std::string_view name) {
        const auto item = std::ranges::find_if(reflectionItems, [=](const auto& item) {
            return item.space == space && item.name == name;
        });
        return item == std::end(reflectionItems) ? nullptr : item;
    }

    inline constexpr ReflectionKind reflectionItemKind(std::string_view name) {
        if (name == "Trait" || name == "ElementTrait") return ReflectionKind::Trait;
        if (!name.empty() && name.front() >= 'A' && name.front() <= 'Z') return ReflectionKind::Type;
        return ReflectionKind::Value;
    }

    inline constexpr std::string_view reflectionKindName(ReflectionKind kind) {
        switch (kind) {
            case ReflectionKind::Value: return "value";
            case ReflectionKind::Type: return "type";
            case ReflectionKind::Trait: return "trait";
            case ReflectionKind::Pack: return "pack";
            case ReflectionKind::Function: return "function";
        }
        return {};
    }

    inline constexpr std::optional<HandleKind> reflectionPackKind(std::string_view item) {
        if (item == "fields") return HandleKind::Field;
        if (item == "variants") return HandleKind::Variant;
        if (item == "args") return HandleKind::Argument;
        if (item == "params") return HandleKind::Parameter;
        if (item == "captures") return HandleKind::Capture;
        return {};
    }

    inline constexpr std::string_view handleKindName(HandleKind kind) {
        switch (kind) {
            case HandleKind::Field: return "field";
            case HandleKind::Variant: return "variant";
            case HandleKind::Argument: return "argument";
            case HandleKind::Parameter: return "parameter";
            case HandleKind::Capture: return "capture";
        }
        return {};
    }
} // namespace AOO::Frontend