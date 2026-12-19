#pragma once

#include <cstddef>
#include <map>
#include <utility>

#include <clang/AST/Decl.h>
#include <clang/Frontend/ASTUnit.h>

#include "source.hpp"

namespace AOO::Backend {
    struct CNativeDeclarations {
        using Site = std::pair<Frontend::FileID, std::size_t>;
        std::map<Site, const clang::NamedDecl*> declarations;
        std::map<Frontend::FileID, clang::ASTUnit*> units;
        std::map<std::pair<Frontend::FileID, Site>, const clang::RecordDecl*> records;
    };
} // namespace AOO::Backend