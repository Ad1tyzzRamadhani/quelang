#include "semantic.hpp"

#include <algorithm>
#include <cctype>
#include <functional>
#include <iostream>
#include <limits>
#include <typeinfo>
#include <unordered_map>
#include <unordered_set>

namespace {

static std::string joinQualified(const std::vector<std::string>& parts) {
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out += "::";
        out += parts[i];
    }
    return out;
}

} // namespace

bool SemanticAnalyzer::analyze(FileProgram& program) {
    reset();
    registerProgram(program);
    resolveProgram(program);
    return !hasErrors();
}

static std::unique_ptr<Type> cloneType(const Type* src);

static TypeModifier cloneModifier(const TypeModifier& mod) {
    TypeModifier copy;
    copy.kind = mod.kind;
    copy.func_return = cloneType(mod.func_return.get());
    copy.throws_type = cloneType(mod.throws_type.get());
    for (const auto& p : mod.func_params) {
        if (p) copy.func_params.push_back(cloneType(p.get()));
    }
    return copy;
}

static std::unique_ptr<Type> cloneType(const Type* src) {
    if (!src) return nullptr;
    auto out = std::make_unique<Type>();
    out->qualifiers = src->qualifiers;
    out->is_array = src->is_array;
    out->unsized_array = src->unsized_array;
    if (src->base) {
        out->base = std::make_unique<QualifiedName>(*src->base);
    }
    if (src->bit_width) {
        out->bit_width = std::make_unique<Literal>(*src->bit_width);
    }
    for (const auto& dim : src->array_dims) {
        if (dim) out->array_dims.push_back(std::make_unique<Literal>(*dim));
    }
    out->modifiers.reserve(src->modifiers.size());
    for (const auto& mod : src->modifiers) {
        out->modifiers.push_back(cloneModifier(mod));
    }
    return out;
}



bool SemanticAnalyzer::hasErrors() const {
    return std::any_of(
        diagnostics_.begin(), diagnostics_.end(),
        [](const SemanticDiagnostic& d) {
            return d.severity == SemanticSeverity::Error;
        }
    );
}

void SemanticAnalyzer::reset() {
    diagnostics_.clear();
    namespace_stack_.clear();
    function_stack_.clear();
    current_struct_.clear();
    // SymbolTable intentionally has no reset API. A fresh analyzer is the
    // intended lifetime for one semantic-analysis run.
    symbols_ = SymbolTable();
}

void SemanticAnalyzer::error(const Node* node, const std::string& message) {
    SemanticDiagnostic d;
    d.severity = SemanticSeverity::Error;
    d.message = message;
    if (node) {
        d.file = node->file;
        d.line = node->line_start;
        d.column = node->column_start;
        if (d.line <= 0 || d.column <= 0) {
            std::cerr << "[DEBUG] Node type " << typeid(*node).name()
                      << " has invalid position: line=" << d.line
                      << ", col=" << d.column << "\n";
        }
    } else {
        std::cerr << "[DEBUG] error() called with nullptr node for message: " << message << "\n";
    }
    diagnostics_.push_back(std::move(d));
}

void SemanticAnalyzer::warning(const Node* node, const std::string& message) {
    SemanticDiagnostic d;
    d.severity = SemanticSeverity::Warning;
    d.message = message;
    if (node) {
        d.file = node->file;
        d.line = node->line_start;
        d.column = node->column_start;
    }
    d.is_warning = true;
    diagnostics_.push_back(std::move(d));
}

std::string SemanticAnalyzer::qualifiedName(const QualifiedName& name) const {
    return joinQualified(name.parts);
}

std::string SemanticAnalyzer::qualifiedName(const std::unique_ptr<QualifiedName>& name) const {
    return name ? qualifiedName(*name) : std::string{};
}

std::string SemanticAnalyzer::currentNamespace() const {
    return joinQualified(namespace_stack_);
}

std::string SemanticAnalyzer::currentFunctionName() const {
    if (function_stack_.empty()) return {};
    if (!function_stack_.back().function || !function_stack_.back().function->name)
        return {};
    return qualifiedName(function_stack_.back().function->name);
}

bool SemanticAnalyzer::declareSymbol(std::unique_ptr<SemanticSymbol> symbol,
                                     const Node* node) {
    if (!symbol) return false;

    const std::string name = symbol->name;
    if (!symbols_.declare(std::move(symbol))) {
        error(node, "redeclaration of '" + name + "'");
        return false;
    }
    return true;
}

SemanticSymbol* SemanticAnalyzer::resolveQualified(const QualifiedName& name) const {
    if (name.is_absolute) {
        std::string full = joinQualified(name.parts);
        SemanticSymbol* symbol = symbols_.lookup(full);
        if (!symbol) {
            return nullptr;
        }
        return symbol;
    }
    const std::string full = qualifiedName(name);
    if (auto* s = symbols_.lookup(full)) return s;

    if (name.parts.size() == 1) {
        return resolveSymbol(name.parts.front());
    }

    return nullptr;
}

SemanticSymbol* SemanticAnalyzer::resolveQualified(const std::unique_ptr<QualifiedName>& name) const {
    return name ? resolveQualified(*name) : nullptr;
}

SemanticSymbol* SemanticAnalyzer::resolveSymbolInNamespace(const std::string& name) const {
    if (auto* direct = symbols_.lookup(name)) return direct;

    std::string ns = currentNamespace();
    while (!ns.empty()) {
        if (auto* s = symbols_.lookup(ns + "::" + name)) return s;
        const size_t p = ns.rfind("::");
        if (p == std::string::npos) break;
        ns.erase(p);
    }

    return nullptr;
}

SemanticSymbol* SemanticAnalyzer::resolveSymbol(const std::string& name) const {
    if (name.empty())
        return nullptr;
    if (name.find("::") != std::string::npos) {
        if (auto* s = symbols_.lookup(name)) return s;
        if (!current_struct_.empty()) {
            std::string owner = current_struct_;
            while (!owner.empty()) {
                if (auto* symbol = symbols_.lookup(owner + "::" + name)) {
                    return symbol;
                }
                const size_t pos = owner.rfind("::");
                if (pos == std::string::npos) break;
                owner.erase(pos);
            }
        }
        return resolveSymbolInNamespace(name);
    }

    if (!current_struct_.empty()) {
        std::string owner = current_struct_;
        while (!owner.empty()) {
            if (auto* symbol = symbols_.lookup(owner + "::" + name)) {
                return symbol;
            }
            const size_t pos = owner.rfind("::");
            if (pos == std::string::npos) break;
            owner.erase(pos);
        }
    }

    return resolveSymbolInNamespace(name);
}

void SemanticAnalyzer::registerProgram(FileProgram& program) {
    for (auto& decl : program.decls) {
        if (decl) registerNode(*decl);
    }
}

void SemanticAnalyzer::registerNode(Node& node) {
    if (auto* v = dynamic_cast<VarDecl*>(&node)) return registerVar(*v);
    if (auto* f = dynamic_cast<Function*>(&node)) return registerFunction(*f);
    if (auto* s = dynamic_cast<StructDef*>(&node)) return registerStruct(*s);
    if (auto* iface = dynamic_cast<InterfaceDef*>(&node)) return registerInterface(*iface);
    if (auto* e = dynamic_cast<EnumDef*>(&node)) return registerEnum(*e);
    if (auto* u = dynamic_cast<UnionDef*>(&node)) return registerUnion(*u);
    if (auto* n = dynamic_cast<NamespaceDecl*>(&node)) return registerNamespace(*n);
    if (auto* fd = dynamic_cast<ForwardDecl*>(&node)) return registerForward(*fd);
}

void SemanticAnalyzer::registerVar(VarDecl& decl) {
    const bool is_global = function_stack_.empty();
    const std::string ns = currentNamespace();

    for (auto& item : decl.items) {
        auto symbol = std::make_unique<SemanticSymbol>();
        symbol->name = ns.empty() ? item.name : ns + "::" + item.name;
        symbol->qualified_name = symbol->name;
        symbol->kind = SymbolKind::Variable;
        symbol->declaration = &decl;
        symbol->visibility = decl.visibility;
        symbol->type = decl.type.get();
        symbol->is_static = decl.is_static || is_global;
        symbol->is_extern = decl.is_extern;
        symbol->is_atomic = decl.is_atomic;
        symbol->is_defined = true;
        symbol->state = SymbolState::Valid;

        if (is_global && !decl.is_static && !decl.is_extern) {
            bool is_const = false;
            if (decl.type) {
                for (auto q : decl.type->qualifiers) {
                    if (q == TypeQualifier::Const) {
                        is_const = true;
                        break;
                    }
                }
            }

            if (!is_const) {
                warning(&decl,
                    "Mutable global variable '" + symbol->name +
                    "' is discouraged and can cause data races. " +
                    "Consider using 'const' for compile-time constants or 'thread_local' for isolated state."
                );
            }
        }

        declareSymbol(std::move(symbol), &decl);
    }
}

void SemanticAnalyzer::registerFunction(Function& fn) {
    auto symbol = std::make_unique<SemanticSymbol>();
    symbol->name = currentNamespace().empty()
        ? qualifiedName(fn.name)
        : currentNamespace() + "::" + qualifiedName(fn.name);
    symbol->kind = SymbolKind::Function;
    symbol->declaration = &fn;
    symbol->visibility = fn.visibility;
    symbol->type = fn.return_types.get();
    symbol->is_static = fn.is_static;
    symbol->is_const = fn.is_const;
    symbol->is_noreturn = fn.is_noreturn;
    symbol->is_throws = fn.is_throws;
    symbol->is_defined = fn.body != nullptr;
    symbol->qualified_name = symbol->name;
    symbol->function_signature = std::make_unique<FunctionSignature>();
    symbol->function_signature->return_type = fn.return_types.get();
    symbol->function_signature->throws_type = fn.throws_type.get();
    symbol->function_signature->is_const = fn.is_const;
    symbol->function_signature->is_noreturn = fn.is_noreturn;
    symbol->function_signature->is_throws = fn.is_throws;
    for (auto& p : fn.params) {
        if (p.type) symbol->function_signature->parameters.push_back(p.type.get());
    }
    declareSymbol(std::move(symbol), &fn);
}

void SemanticAnalyzer::registerForward(ForwardDecl& decl) {
    auto symbol = std::make_unique<SemanticSymbol>();
    symbol->name = currentNamespace().empty()
        ? qualifiedName(decl.name)
        : currentNamespace() + "::" + qualifiedName(decl.name);
    symbol->kind = decl.kind == ForwardDecl::Kind::Struct
        ? SymbolKind::ForwardStruct
        : SymbolKind::ForwardFunction;
    symbol->declaration = &decl;
    symbol->visibility = decl.visibility;
    symbol->type = decl.return_types.get();
    symbol->is_static = decl.is_static;
    symbol->is_extern = decl.is_extern;
    symbol->is_const = decl.is_const;
    symbol->is_noreturn = decl.is_noreturn;
    symbol->is_throws = decl.is_throws;
    symbol->is_forward = true;
    symbol->is_defined = false;
    symbol->qualified_name = symbol->name;
    if (decl.kind == ForwardDecl::Kind::Function) {
        symbol->function_signature = std::make_unique<FunctionSignature>();
        symbol->function_signature->return_type = decl.return_types.get();
        symbol->function_signature->throws_type = decl.throws_type.get();
        symbol->function_signature->is_const = decl.is_const;
        symbol->function_signature->is_noreturn = decl.is_noreturn;
        symbol->function_signature->is_throws = decl.is_throws;
        for (auto& p : decl.params) {
            if (p) symbol->function_signature->parameters.push_back(p.get());
        }
    }
    declareSymbol(std::move(symbol), &decl);
}

void SemanticAnalyzer::registerStruct(StructDef& st) {
    auto symbol = std::make_unique<SemanticSymbol>();
    symbol->name = currentNamespace().empty()
        ? qualifiedName(st.name)
        : currentNamespace() + "::" + qualifiedName(st.name);
    symbol->kind = SymbolKind::Struct;
    symbol->declaration = &st;
    symbol->visibility = st.visibility;
    symbol->is_defined = true;
    symbol->default_field = st.default_field.value_or("");
    symbol->qualified_name = symbol->name;
    declareSymbol(std::move(symbol), &st);

    namespace_stack_.push_back(qualifiedName(st.name));
    for (auto& member : st.members) {
        if (auto* en = dynamic_cast<EnumDef*>(member.get())) {
            registerEnum(*en);
        }
        if (auto* nested = dynamic_cast<StructDef*>(member.get())) {
            registerStruct(*nested);
        }
        if (auto* nested_union = dynamic_cast<UnionDef*>(member.get())) {
            registerUnion(*nested_union);
        }
    }
    namespace_stack_.pop_back();
}

void SemanticAnalyzer::registerInterface(InterfaceDef& iface) {
    const std::string iface_name = currentNamespace().empty()
        ? qualifiedName(iface.name)
        : currentNamespace() + "::" + qualifiedName(iface.name);

    auto symbol = std::make_unique<SemanticSymbol>();
    symbol->name = iface_name;
    symbol->qualified_name = iface_name;
    symbol->kind = SymbolKind::Interface;
    symbol->declaration = &iface;
    symbol->visibility = iface.visibility;
    symbol->is_defined = true;
    declareSymbol(std::move(symbol), &iface);
}

void SemanticAnalyzer::registerEnum(EnumDef& en) {
    const std::string enum_name = currentNamespace().empty()
        ? qualifiedName(en.name)
        : currentNamespace() + "::" + qualifiedName(en.name);

    auto symbol = std::make_unique<SemanticSymbol>();
    symbol->name = enum_name;
    symbol->kind = SymbolKind::Enum;
    symbol->declaration = &en;
    symbol->visibility = en.visibility;
    symbol->is_defined = true;
    symbol->qualified_name = enum_name;
    declareSymbol(std::move(symbol), &en);

    for (auto& item : en.items) {
        auto item_symbol = makeEnumItemSymbol(item, en);
        item_symbol->name = enum_name + "::" + item.name;
        item_symbol->qualified_name = item_symbol->name;
        declareSymbol(std::move(item_symbol), &en);
    }
}

void SemanticAnalyzer::registerUnion(UnionDef& un) {
    auto symbol = std::make_unique<SemanticSymbol>();
    symbol->name = currentNamespace().empty()
        ? qualifiedName(un.name)
        : currentNamespace() + "::" + qualifiedName(un.name);
    symbol->kind = SymbolKind::Union;
    symbol->declaration = &un;
    symbol->visibility = un.visibility;
    symbol->is_defined = true;
    symbol->default_field = un.default_field.value_or("");
    symbol->qualified_name = symbol->name;
    declareSymbol(std::move(symbol), &un);
}

void SemanticAnalyzer::registerNamespace(NamespaceDecl& ns) {
    auto symbol = std::make_unique<SemanticSymbol>();
    symbol->name = qualifiedName(ns.name);
    symbol->kind = SymbolKind::Namespace;
    symbol->declaration = &ns;
    symbol->is_defined = true;
    symbol->qualified_name = symbol->name;
    declareSymbol(std::move(symbol), &ns);

    namespace_stack_.push_back(qualifiedName(ns.name));
    for (auto& item : ns.items) {
        if (item) registerNode(*item);
    }
    namespace_stack_.pop_back();
}

void SemanticAnalyzer::resolveProgram(FileProgram& program) {
    for (auto& decl : program.decls) {
        if (decl) resolveNode(*decl);
    }
}

void SemanticAnalyzer::resolveNode(Node& node) {
    if (auto* v = dynamic_cast<VarDecl*>(&node)) return resolveVar(*v);
    if (auto* f = dynamic_cast<Function*>(&node)) return resolveFunction(*f);
    if (auto* s = dynamic_cast<StructDef*>(&node)) return resolveStruct(*s);
    if (auto* iface = dynamic_cast<InterfaceDef*>(&node)) return resolveInterface(*iface);
    if (auto* e = dynamic_cast<EnumDef*>(&node)) return resolveEnum(*e);
    if (auto* u = dynamic_cast<UnionDef*>(&node)) return resolveUnion(*u);
    if (auto* n = dynamic_cast<NamespaceDecl*>(&node)) return resolveNamespace(*n);
    if (auto* fd = dynamic_cast<ForwardDecl*>(&node)) return resolveForward(*fd);
}

void SemanticAnalyzer::resolveNamespace(NamespaceDecl& ns) {
    namespace_stack_.push_back(qualifiedName(ns.name));
    for (auto& item : ns.items) {
        if (item) resolveNode(*item);
    }
    namespace_stack_.pop_back();
}

void SemanticAnalyzer::resolveVar(VarDecl& decl) {
    if (!validateType(decl.type.get(), &decl, false)) return;

    for (auto& item : decl.items) {
        for (auto& dim : decl.type->array_dims) {
            if (dim) {
                TypeView t = analyzeLiteral(dim.get());
                requireIntegral(t, dim.get(), "array dimension");
            }
        }
        if (item.init) {
            TypeView target = view(decl.type.get());

            if (item.init->kind == Expr::Kind::ArrayLiteral) {
                if (decl.type->array_dims.empty()) {
                    error(item.init.get(), "array literal requires an array declaration type");
                } else {
                    std::vector<int> dims;
                    for (auto& dim : decl.type->array_dims) {
                        dims.push_back(std::stoi(dim->value));
                    }
                    TypeView init = analyzeArrayLiteral(item.init.get(), dims);
                    if (init.valid && !sameType(target, init)) {
                        error(item.init.get(), "array literal element type " +
                            typeString(init) + " does not match array element type " +
                            typeString(target));
                    }
                }
            } else if (item.init->kind == Expr::Kind::StructInit) {
                SemanticSymbol* type_symbol = resolveSymbol(target.base);
                auto* st = type_symbol ? dynamic_cast<StructDef*>(type_symbol->declaration) : nullptr;
                if (st) {
                    std::unordered_set<std::string> initialized;
                    for (auto& field : item.init->struct_init.fields) {
                        if (!field.second) continue;
                        if (!field.first.has_value()) {
                            error(field.second.get(), "struct initializer field is missing a name");
                            continue;
                        }
                        const std::string& name = *field.first;
                        if (!initialized.insert(name).second) {
                            error(field.second.get(), "duplicate struct initializer field '" + name + "'");
                            continue;
                        }
                        MemberInfo member = findMemberInStruct(*st, name);
                        if (!member.found || !member.type || member.is_function) {
                            error(field.second.get(), "unknown struct initializer field '" + name + "'");
                            continue;
                        }
                        TypeView actual = analyzeExpr(field.second.get());
                        TypeView expected = view(member.type);
                        if (!isAssignable(expected, actual)) {
                            error(field.second.get(), "cannot initialize struct field '" + name + "' of type " +
                                typeString(expected) + " with " + typeString(actual));
                        }
                    }
                } else {
                    error(item.init.get(), "struct initializer requires a struct type, got " + typeString(target));
                }
            } else {
                const bool is_explicit_move =
                    item.init->kind == Expr::Kind::Move ||
                    (item.init->kind == Expr::Kind::Unary && item.init->unary.op == UnaryOp::Move);
                TypeView init = analyzeExpr(item.init.get());
                if (init.valid && isNoCopyType(init) && !is_explicit_move) {
                    error(item.init.get(), "cannot copy NoCopy pointer/value of type " +
                        typeString(init) + "; use 'move' to transfer ownership");
                }
                if (!isAssignable(target, init) && !target.is_coroutine) {
                    error(item.init.get(), "cannot initialize '" + item.name + "' of type " +
                        typeString(target) + " with " + typeString(init));
                }
            }
        }
    }
}

void SemanticAnalyzer::resolveForward(ForwardDecl& decl) {
    if (decl.kind == ForwardDecl::Kind::Struct) return;
    validateType(decl.return_types.get(), &decl, true);
    if (decl.throws_type) validateType(decl.throws_type.get(), &decl, false);
    for (auto& p : decl.params) {
        if (p) validateType(p.get(), &decl, false);
    }
}

void SemanticAnalyzer::resolveEnum(EnumDef& en) {
    if (en.underlying_type) validateType(en.underlying_type.get(), &en, false);
    std::unordered_set<std::string> names;
    for (auto& item : en.items) {
        if (!names.insert(item.name).second)
            error(&en, "duplicate enum item '" + item.name + "'");
        if (item.value) analyzeExpr(item.value.get());
    }
}

void SemanticAnalyzer::resolveUnion(UnionDef& un) {
    std::unordered_set<std::string> names;
    for (auto& field : un.fields) {
        if (!names.insert(field.name).second)
            error(&un, "duplicate union field '" + field.name + "'");
        validateType(field.type.get(), &un, false);
    }
    if (un.default_field && names.find(*un.default_field) == names.end())
        error(&un, "unknown default union field '" + *un.default_field + "'");
}

void SemanticAnalyzer::resolveStruct(StructDef& st) {
    const std::string old_struct = current_struct_;
    const std::string local_name = qualifiedName(st.name);
    const std::string ns = currentNamespace();

    if (!old_struct.empty()) {
        current_struct_ = old_struct + "::" + local_name;
    } else {
        current_struct_ = ns.empty()
            ? local_name
            : ns + "::" + local_name;
    }

    std::unordered_set<std::string> field_names;
    InterfaceDef* base_iface = nullptr;
    if (st.base && !st.base->parts.empty()) {
        const std::string base_name = qualifiedName(*st.base);
        SemanticSymbol* base_sym = resolveSymbol(base_name);
        if (!base_sym) {
            error(&st, "unknown base interface '" + base_name + "'");
        } else if (base_sym->kind != SymbolKind::Interface) {
            error(&st, "'" + base_name + "' is not an interface");
        } else if (!accessAllowed(base_sym->visibility, currentNamespace())) {
            error(&st, "base interface '" + base_name + "' is private");
        } else {
            base_iface = dynamic_cast<InterfaceDef*>(base_sym->declaration);
            if (base_iface) {
                for (const auto& bf : base_iface->fields) {
                    field_names.insert(bf.name);
                }
            }
        }
    }

    for (auto& member : st.members) {
        if (auto* field = dynamic_cast<VarDecl*>(member.get())) {
            for (auto& item : field->items) {
                if (!field_names.insert(item.name).second)
                    error(field, "duplicate struct field '" + item.name + "'");
            }
            validateType(field->type.get(), field, false);
            for (auto& item : field->items) {
                if (item.init) analyzeExpr(item.init.get());
            }
        } else if (member) {
            resolveNode(*member);
        }
    }

    if (base_iface) {
        for (const auto& im : base_iface->methods) {
            MemberInfo impl = findMemberInStruct(st, im.name);
            if (!impl.found || !impl.is_function || !impl.function) {
                error(&st, "struct '" + current_struct_ +
                    "' does not implement interface method '" + im.name + "'");
                continue;
            }

            TypeView expected_ret = view(im.return_types.get());
            TypeView actual_ret = view(impl.function->return_types.get());
            if (!sameType(expected_ret, actual_ret)) {
                error(impl.function, "return type of method '" + im.name +
                    "' in '" + current_struct_ + "' (" + typeString(actual_ret) +
                    ") does not match interface '" + qualifiedName(base_iface->name) +
                    "' (" + typeString(expected_ret) + ")");
            }

            if (impl.function->params.size() != im.params.size()) {
                error(impl.function, "parameter count of method '" + im.name +
                    "' in '" + current_struct_ + "' does not match interface");
                continue;
            }

            for (size_t i = 0; i < im.params.size(); ++i) {
                TypeView exp_p = view(im.params[i].type.get());
                TypeView act_p = view(impl.function->params[i].type.get());
                if (!sameType(exp_p, act_p)) {
                    error(impl.function, "parameter " + std::to_string(i + 1) +
                        " of method '" + im.name + "' expects " + typeString(exp_p) +
                        ", got " + typeString(act_p));
                }
            }
        }
    }

    if (st.default_field) {
        const std::string& default_name = *st.default_field;
        if (field_names.find(default_name) == field_names.end()) {
            error(&st, "unknown default struct field '" + default_name + "'");
        } else {
            MemberInfo member = findMemberInStruct(st, default_name);
            if (!member.found || !member.type || member.is_function) {
                error(&st, "default field '" + default_name + "' must be a data field");
            } else if (!validateType(member.type, &st, false)) {
                error(&st, "invalid type for default field '" + default_name + "'");
            }
        }
    }

    if (st.ctor) analyzeConstructor(*st.ctor, current_struct_);
    if (st.default_ctor) analyzeConstructor(*st.default_ctor, current_struct_);
    if (st.dtor) analyzeDestructor(*st.dtor, current_struct_);

    current_struct_ = old_struct;
}

void SemanticAnalyzer::resolveInterface(InterfaceDef& iface) {
    std::unordered_set<std::string> field_names;
    for (auto& f : iface.fields) {
        if (!field_names.insert(f.name).second) {
            error(&iface, "duplicate interface field '" + f.name + "'");
        }
        validateType(f.type.get(), &iface, false);
    }

    std::unordered_set<std::string> method_names;
    for (auto& m : iface.methods) {
        if (!method_names.insert(m.name).second) {
            error(&iface, "duplicate interface method '" + m.name + "'");
        }
        validateType(m.return_types.get(), &iface, true);
        if (m.throws_type) {
            validateType(m.throws_type.get(), &iface, false);
        }
        for (auto& p : m.params) {
            validateType(p.type.get(), &iface, false);
            if (p.init) analyzeExpr(p.init.get());
        }
    }
}

void SemanticAnalyzer::resolveFunction(Function& fn) {
    validateType(fn.return_types.get(), &fn, true);
    if (fn.throws_type) validateType(fn.throws_type.get(), &fn, false);
    for (auto& p : fn.params) {
        validateType(p.type.get(), &fn, false);
        if (p.init) analyzeExpr(p.init.get());
    }
    if (fn.body) analyzeFunctionBody(fn);
}

void SemanticAnalyzer::analyzeFunctionBody(Function& fn) {
    FunctionContext ctx;
    ctx.function = &fn;
    ctx.return_type = fn.return_types.get();
    ctx.throws_type = fn.throws_type.get();
    ctx.is_noreturn = fn.is_noreturn;
    ctx.is_throws = fn.is_throws;
    ctx.struct_name = current_struct_;
    function_stack_.push_back(std::move(ctx));

    symbols_.enterScope(qualifiedName(fn.name));

    for (auto& param : fn.params) {
        auto symbol = std::make_unique<SemanticSymbol>();
        symbol->name = param.name;
        symbol->kind = SymbolKind::Parameter;
        symbol->declaration = &fn;
        symbol->type = param.type.get();
        symbol->is_defined = true;
        symbol->state = SymbolState::Valid;
        declareSymbol(std::move(symbol), &fn);
    }

    if (fn.body) {
        analyzeStmt(*fn.body);

        std::function<bool(const Expr*)> exprFallsThrough = [&](const Expr* expr) -> bool {
            if (!expr) return true;
            if (expr->kind != Expr::Kind::Postfix) return true;
            if (expr->postfix.ops.empty() || expr->postfix.ops.back().kind != Expr::PostfixOp::Kind::Call)
                return true;

            const Expr* base = expr->postfix.base.get();
            if (base && base->kind == Expr::Kind::Ident && base->ident) {
                SemanticSymbol* s = resolveSymbol(qualifiedName(*base->ident));
                return !(s && s->is_noreturn);
            }
            return true;
        };

        std::function<bool(const Stmt*)> canFallThrough = [&](const Stmt* stmt) -> bool {
            if (!stmt) return true;
            switch (stmt->kind) {
                case Stmt::Kind::Return:
                case Stmt::Kind::ThrowStmt:
                    return false;
                case Stmt::Kind::ExprStmt:
                    return exprFallsThrough(stmt->expr_stmt.get());
                case Stmt::Kind::Block: {
                    for (const auto& child : stmt->block.stmts) {
                        if (child && !canFallThrough(child.get())) return false;
                    }
                    return true;
                }
                case Stmt::Kind::If: {
                    if (!stmt->if_stmt.else_block) return true;
                    if (canFallThrough(stmt->if_stmt.then_block.get())) return true;
                    for (const auto& branch : stmt->if_stmt.elifs) {
                        if (canFallThrough(branch.block.get())) return true;
                    }
                    return canFallThrough(stmt->if_stmt.else_block.get());
                }
                case Stmt::Kind::Unsafe:
                    return canFallThrough(stmt->unsafe_stmt.stmt.get());
                case Stmt::Kind::SwitchCase: {
                    bool has_default = false;
                    for (const auto& c : stmt->switch_stmt.cases) {
                        if (c.is_default) has_default = true;
                        if (!c.body || canFallThrough(c.body.get())) return true;
                    }
                    return !has_default ? true : false;
                }
                case Stmt::Kind::DoStmt:
                    return canFallThrough(stmt->do_stmt.body.get());
                default:
                    return true;
            }
        };

        const bool falls_through = canFallThrough(fn.body.get());
        if (fn.is_noreturn) {
            if (falls_through)
                error(&fn, "noreturn function can reach the end normally");
        } else if (!view(fn.return_types.get()).valid || !isVoid(view(fn.return_types.get()))) {
            if (falls_through)
                error(&fn, "non-void function can reach the end without returning a value");
        }
    }

    symbols_.exitScope();
    function_stack_.pop_back();
}

void SemanticAnalyzer::analyzeConstructor(Constructor& ctor, const std::string& owner) {
    FunctionContext ctx;
    ctx.return_type = nullptr;
    ctx.is_coroutine = false;
    ctx.struct_name = owner;
    function_stack_.push_back(std::move(ctx));
    symbols_.enterScope("construct");
    for (auto& param : ctor.params) {
        if (param.type) validateType(param.type.get(), &ctor, false);
        auto symbol = std::make_unique<SemanticSymbol>();
        symbol->name = param.name;
        symbol->kind = SymbolKind::Parameter;
        symbol->declaration = &ctor;
        symbol->type = param.type.get();
        symbol->is_defined = true;
        symbol->state = SymbolState::Valid;
        declareSymbol(std::move(symbol), &ctor);
        if (param.init) analyzeExpr(param.init.get());
    }
    if (ctor.body) analyzeStmt(*ctor.body);
    symbols_.exitScope();
    function_stack_.pop_back();
}

void SemanticAnalyzer::analyzeDestructor(Destructor& dtor, const std::string& owner) {
    FunctionContext ctx;
    ctx.return_type = nullptr;
    ctx.is_coroutine = false;
    ctx.struct_name = owner;
    function_stack_.push_back(std::move(ctx));
    symbols_.enterScope("drop");
    if (dtor.body) analyzeStmt(*dtor.body);
    symbols_.exitScope();
    function_stack_.pop_back();
}

void SemanticAnalyzer::analyzeBlock(Stmt& stmt) {
    symbols_.enterScope("block");
    for (auto& child : stmt.block.stmts) {
        if (child) analyzeStmt(*child);
    }
    symbols_.exitScope();
}

void SemanticAnalyzer::analyzeVarDecl(VarDecl& decl) {
    if (!validateType(decl.type.get(), &decl, false)) return;
    for (auto& item : decl.items) {
        auto symbol = std::make_unique<SemanticSymbol>();
        symbol->name = item.name;
        symbol->kind = SymbolKind::Variable;
        symbol->declaration = &decl;
        symbol->visibility = decl.visibility;
        symbol->type = decl.type.get();
        symbol->is_static = decl.is_static;
        symbol->is_extern = decl.is_extern;
        symbol->is_atomic = decl.is_atomic;
        symbol->is_defined = true;
        symbol->state = SymbolState::Valid;
        if (!declareSymbol(std::move(symbol), &decl)) continue;
        if (item.init) {
            TypeView target = view(decl.type.get());
            if (item.init->kind == Expr::Kind::ArrayLiteral) {
                if (decl.type->array_dims.empty()) {
                    error(item.init.get(), "array literal requires an array declaration type");
                } else {
                    std::vector<int> dims;
                    for (auto& dim : decl.type->array_dims) {
                        dims.push_back(std::stoi(dim->value));
                    }
                    TypeView init = analyzeArrayLiteral(item.init.get(), dims);
                    if (init.valid && !sameType(target, init)) {
                        error(item.init.get(), "array literal element type " +
                            typeString(init) + " does not match array element type " +
                            typeString(target));
                    }
                }
            } else if (item.init->kind == Expr::Kind::StructInit) {
                SemanticSymbol* type_symbol = resolveSymbol(target.base);
                auto* st = type_symbol ? dynamic_cast<StructDef*>(type_symbol->declaration) : nullptr;
                if (st) {
                    std::unordered_set<std::string> initialized;
                    for (auto& field : item.init->struct_init.fields) {
                        if (!field.second) continue;
                        if (!field.first.has_value()) {
                            error(field.second.get(), "struct initializer field is missing a name");
                            continue;
                        }
                        const std::string& name = *field.first;
                        if (!initialized.insert(name).second) {
                            error(field.second.get(), "duplicate struct initializer field '" + name + "'");
                            continue;
                        }
                        MemberInfo member = findMemberInStruct(*st, name);
                        if (!member.found || !member.type || member.is_function) {
                            error(field.second.get(), "unknown struct initializer field '" + name + "'");
                            continue;
                        }
                        TypeView actual;
                        TypeView expected = view(member.type);
                        if (field.second->kind == Expr::Kind::StructInit) {
                            actual = analyzeStructInit(field.second.get(), &expected);
                        } else {
                            actual = analyzeExpr(field.second.get());
                        }
                        if (!isAssignable(expected, actual)) {
                            error(field.second.get(), "cannot initialize struct field '" + name + "' of type " +
                                typeString(expected) + " with " + typeString(actual));
                        }
                    }
                } else {
                    error(item.init.get(), "struct initializer requires a struct type, got " + typeString(target));
                }
            } else {
                const bool is_explicit_move =
                    item.init->kind == Expr::Kind::Move ||
                    (item.init->kind == Expr::Kind::Unary && item.init->unary.op == UnaryOp::Move);
                TypeView init = analyzeExpr(item.init.get());
                if (init.valid && isNoCopyType(init) && !is_explicit_move) {
                    error(item.init.get(), "cannot copy NoCopy pointer/value of type " +
                        typeString(init) + "; use 'move' to transfer ownership");
                }
                if (!isAssignable(target, init) && !target.is_coroutine) {
                    error(item.init.get(), "cannot initialize '" + item.name + "' of type " +
                        typeString(target) + " with " + typeString(init));
                }
            }
        }
    }
}

void SemanticAnalyzer::analyzeArrayStream(Stmt& stmt) {
    if (!stmt.array_stream.target) return;

    if (!isLValue(stmt.array_stream.target.get())) {
        error(stmt.array_stream.target.get(), "left side of array stream '<-' must be an lvalue");
        return;
    }

    TypeView target_type = analyzeExpr(stmt.array_stream.target.get());
    if (!target_type.valid) return;

    if (std::find(target_type.qualifiers.begin(), target_type.qualifiers.end(), TypeQualifier::Const)
        != target_type.qualifiers.end()) {
        error(stmt.array_stream.target.get(), "cannot stream into a const target buffer");
        return;
    }

    bool is_array_type = target_type.is_array || !target_type.array_size.empty() || target_type.unsized_array;
    bool is_pointer_or_ref = isPointerLike(target_type);

    if (!is_array_type && !is_pointer_or_ref) {
        error(stmt.array_stream.target.get(),
            "target of array stream '<-' must be an array, pointer, or reference type, got '" +
            typeString(target_type) + "'");
        return;
    }

    for (auto& src : stmt.array_stream.sources) {
        if (!src) continue;
        TypeView src_type = analyzeExpr(src.get());
        if (!src_type.valid) continue;
        if (!isAssignable(target_type, src_type) && !canConvert(target_type, src_type)) {
            error(src.get(), "cannot stream value of type " + typeString(src_type) +
                             " into target of type " + typeString(target_type));
        }
    }
    if (auto* symbol = symbolForLValue(stmt.array_stream.target.get())) {
        symbol->state = SymbolState::Valid;
    }
}

void SemanticAnalyzer::analyzeSwitch(Stmt& stmt) {
    TypeView value = analyzeExpr(stmt.switch_stmt.expr.get());
    if (!value.valid) return;
    function_stack_.back().switch_depth++;
    std::unordered_set<std::string> seen;
    for (auto& c : stmt.switch_stmt.cases) {
        for (auto& lit : c.values) {
            if (!lit) continue;
            TypeView t = analyzeExpr(lit.get());
            if (!isAssignable(value, t))
                error(lit.get(), "switch case type " + typeString(t) +
                    " does not match switch expression type " + typeString(value));
            std::string key;
            if (lit->kind == Expr::Kind::Literal && lit->literal) {
                key = lit->literal->value;
            } else if (lit->ident) {
                key = qualifiedName(lit->ident);
            } else {
                key = "<expr>";
            }
            if (!seen.insert(key).second)
                error(lit.get(), "duplicate switch case '" + key + "'");
        }
        if (c.body) analyzeStmt(*c.body);
    }
    function_stack_.back().switch_depth--;
}

void SemanticAnalyzer::analyzeDo(Stmt& stmt) {
    if (stmt.do_stmt.iscatch && !function_stack_.empty()) {
        function_stack_.back().catch_depth++;
    }

    if (stmt.do_stmt.body) {
        analyzeStmt(*stmt.do_stmt.body);
    }

    if (stmt.do_stmt.cond) {
        TypeView cond = analyzeExpr(stmt.do_stmt.cond.get());
        requireBoolean(cond, stmt.do_stmt.cond.get(), "do/while condition");
    }

    if (stmt.do_stmt.iscatch) {
        symbols_.enterScope("catch");
        if (!stmt.do_stmt.error_var.items.empty()) {
            VarDecl& err = stmt.do_stmt.error_var;
            validateType(err.type.get(), &err, false);
            for (auto& item : err.items) {
                auto symbol = std::make_unique<SemanticSymbol>();
                symbol->name = item.name;
                symbol->kind = SymbolKind::Variable;
                symbol->declaration = &err;
                symbol->type = err.type.get();
                symbol->is_defined = true;
                symbol->state = SymbolState::Valid;
                declareSymbol(std::move(symbol), &err);
            }
        }
        if (stmt.do_stmt.catch_body) analyzeStmt(*stmt.do_stmt.catch_body);
        symbols_.exitScope();

        if (!function_stack_.empty()) {
            function_stack_.back().catch_depth--;
        }
    }
}

void SemanticAnalyzer::analyzeStmt(Stmt& stmt) {
    switch (stmt.kind) {
        case Stmt::Kind::VarDecl:
            analyzeVarDecl(stmt.var_decl);
            return;
        case Stmt::Kind::If: {
            TypeView c = analyzeExpr(stmt.if_stmt.cond.get());
            requireBoolean(c, stmt.if_stmt.cond.get(), "if condition");
            if (stmt.if_stmt.then_block) analyzeStmt(*stmt.if_stmt.then_block);
            for (auto& e : stmt.if_stmt.elifs) {
                TypeView ec = analyzeExpr(e.cond.get());
                requireBoolean(ec, e.cond.get(), "elif condition");
                if (e.block) analyzeStmt(*e.block);
            }
            if (stmt.if_stmt.else_block) analyzeStmt(*stmt.if_stmt.else_block);
            return;
        }
        case Stmt::Kind::While: {
            TypeView c = analyzeExpr(stmt.while_stmt.cond.get());
            requireBoolean(c, stmt.while_stmt.cond.get(), "while condition");
            function_stack_.back().loop_depth++;
            if (stmt.while_stmt.body) analyzeStmt(*stmt.while_stmt.body);
            function_stack_.back().loop_depth--;
            return;
        }
        case Stmt::Kind::DoStmt:
            function_stack_.back().loop_depth++;
            analyzeDo(stmt);
            function_stack_.back().loop_depth--;
            return;
        case Stmt::Kind::ForIn: {
            if (stmt.for_in_stmt.iterable) {
                analyzeExpr(stmt.for_in_stmt.iterable.get());
            }
            symbols_.enterScope("for_in");
            if (stmt.for_in_stmt.var_type) {
                validateType(stmt.for_in_stmt.var_type.get(), &stmt, false);
                auto sym = std::make_unique<SemanticSymbol>();
                sym->name = stmt.for_in_stmt.var_name;
                sym->kind = SymbolKind::Variable;
                sym->declaration = &stmt;
                sym->type = stmt.for_in_stmt.var_type.get();
                sym->is_defined = true;
                sym->state = SymbolState::Valid;
                declareSymbol(std::move(sym), &stmt);
            }
            if (stmt.for_in_stmt.where_cond) {
                TypeView wc = analyzeExpr(stmt.for_in_stmt.where_cond.get());
                requireBoolean(wc, stmt.for_in_stmt.where_cond.get(), "for-in where condition");
            }
            function_stack_.back().loop_depth++;
            if (stmt.for_in_stmt.body) {
                analyzeStmt(*stmt.for_in_stmt.body);
            }
            function_stack_.back().loop_depth--;
            symbols_.exitScope();
            return;
        }
        case Stmt::Kind::Return:
            checkReturn(stmt);
            return;
        case Stmt::Kind::Break:
            if (function_stack_.back().loop_depth == 0 && function_stack_.back().switch_depth == 0)
                error(&stmt, "'break' is not inside a loop or switch");
            return;
        case Stmt::Kind::ArrayStream:
            analyzeArrayStream(stmt);
            return;
        case Stmt::Kind::Continue:
            if (function_stack_.back().loop_depth == 0)
                error(&stmt, "'continue' is not inside a loop");
            return;
        case Stmt::Kind::SwitchCase:
            analyzeSwitch(stmt);
            return;
        case Stmt::Kind::ExprStmt:
            if (stmt.expr_stmt) analyzeExpr(stmt.expr_stmt.get());
            return;
        case Stmt::Kind::Block:
            analyzeBlock(stmt);
            return;
        case Stmt::Kind::ThrowStmt:
            checkThrow(stmt);
            return;
        case Stmt::Kind::Label:
            checkLabel(stmt);
            return;
        case Stmt::Kind::Jump:
            checkJump(stmt);
            return;
        case Stmt::Kind::Unsafe:
            function_stack_.back().unsafe_depth++;
            if (stmt.unsafe_stmt.stmt) analyzeStmt(*stmt.unsafe_stmt.stmt);
            function_stack_.back().unsafe_depth--;
            return;
        case Stmt::Kind::Drop:
            checkDrop(stmt);
            return;
        case Stmt::Kind::Wipe:
            checkWipe(stmt);
            return;
    }
}

/*SemanticAnalyzer::TypeView SemanticAnalyzer::view(Type* type) const {
    TypeView out;
    if (!type || !type->base) return out;
    out.base = qualifiedName(*type->base);
    out.valid = true;
    out.qualifiers = type->qualifiers;
    if (type->bit_width && !type->bit_width->value.empty())
        out.bit_width = std::stoi(type->bit_width->value);
    out.is_array = type->is_array;
    out.unsized_array = type->unsized_array;
    for (auto& mod : type->modifiers) {
        out.modifiers.push_back(mod.kind);
        if (mod.kind == TypeModifier::Kind::FuncPtr) {
            FunctionTypeView fn;
            for (auto& param : mod.func_params)
                fn.parameters.push_back(view(param.get()));
            if (mod.func_return) {
                fn.return_type = mod.func_return.get();
            }
            out.function = std::move(&fn);
        }
    }
    return out;
}*/

SemanticAnalyzer::TypeView SemanticAnalyzer::view(Type* type) const {
    TypeView out;
    if (!type || !type->base) return out;
    out.base = qualifiedName(*type->base);
    out.valid = true;
    out.qualifiers = type->qualifiers;
    if (type->bit_width && !type->bit_width->value.empty())
        out.bit_width = std::stoi(type->bit_width->value);
    out.is_array = type->is_array;
    out.unsized_array = type->unsized_array;
    for (const auto& dim : type->array_dims) {
        if (dim && !dim->value.empty()) {
            out.array_size.push_back(std::stoi(dim->value));
            out.is_array = true;
        }
    }
    for (auto& mod : type->modifiers) {
        out.modifiers.push_back(mod.kind);
        if (mod.kind == TypeModifier::Kind::FuncPtr) {
            FunctionTypeView fn;
            for (auto& param : mod.func_params)
                fn.parameters.push_back(view(param.get()));
            if (mod.func_return) {
                fn.return_type = mod.func_return.get();
            }
            out.function = std::move(&fn);
        }
    }
    return out;
}


SemanticAnalyzer::TypeView SemanticAnalyzer::view(const std::unique_ptr<Type>& type) const {
    return view(type.get());
}

std::string SemanticAnalyzer::typeString(const TypeView& type) const {
    if (!type.valid) return "<invalid>";
    std::string out;
    for (auto q : type.qualifiers) {
        if (q == TypeQualifier::Const) out += "const ";
        else if (q == TypeQualifier::Volatile) out += "volatile ";
        else if (q == TypeQualifier::Atomic) out += "atomic ";
    }
    out += type.base;
    for (auto m : type.modifiers) {
        if (m == TypeModifier::Kind::Pointer) out += "*";
        else if (m == TypeModifier::Kind::Reference) out += "&";
        else if (m == TypeModifier::Kind::Restrict) out += " restrict";
        else if (m == TypeModifier::Kind::FuncPtr) out += "(fnptr)";
    }
    return out;
}

std::string SemanticAnalyzer::typeString(Type* type) const {
    return typeString(view(type));
}

SemanticAnalyzer::TypeView SemanticAnalyzer::resolveTypeView(
    TypeView type,
    const std::string& owner
) const {
    if (!type.valid || type.base.empty() || owner.empty())
        return type;

    if (isBuiltin(type.base))
        return type;

    if (type.base.find("::") != std::string::npos)
        return type;

    std::string scope = owner;
    while (!scope.empty()) {
        const std::string candidate = scope + "::" + type.base;
        if (SemanticSymbol* symbol = symbols_.lookup(candidate)) {
            if (symbol->kind == SymbolKind::Struct ||
                symbol->kind == SymbolKind::Interface ||
                symbol->kind == SymbolKind::Enum ||
                symbol->kind == SymbolKind::Union ||
                symbol->kind == SymbolKind::ForwardStruct) {
                type.base = symbol->qualified_name.empty()
                    ? symbol->name
                    : symbol->qualified_name;
                return type;
            }
        }
        const size_t pos = scope.rfind("::");
        if (pos == std::string::npos) break;
        scope.erase(pos);
    }

    return type;
}

bool SemanticAnalyzer::isNoCopyType(const TypeView& type) const {
    if (!type.valid) return false;
    return std::find(type.modifiers.begin(), type.modifiers.end(), TypeModifier::Kind::Restrict)
        != type.modifiers.end();
}

bool SemanticAnalyzer::canConvert(const TypeView& from, const TypeView& to) const {
    if (!from.valid || !to.valid)
        return false;
    if (isNumeric(from) && isNumeric(to)) {
        const std::string& f = from.base;
        const std::string& t = to.base;
        if (from.bit_width == 4 && t == "nibble") return true;
        if (from.bit_width == to.bit_width) return true;
        if (isSignedInteger(f) && isSignedInteger(t)) {
            return integerRank(f) <= integerRank(t);
        }
        if (isUnsignedInteger(f) && isUnsignedInteger(t)) {
            return integerRank(f) <= integerRank(t);
        }
        if (f == "isize" && t == "int") return true;
        if (f == "usize" && t == "unint") return true;
        if (f == "flong" && t == "float") return true;
        return false;
    }
    if (sameType(from, to))
        return true;

    auto matchesDefaultField = [this](const TypeView& wrapper, const TypeView& value) -> bool {
        if (!wrapper.valid || !value.valid || !wrapper.modifiers.empty()) {
            return false;
        }
        SemanticSymbol* symbol = resolveSymbol(wrapper.base);
        if (!symbol || symbol->kind != SymbolKind::Struct)
            return false;
        auto* st = dynamic_cast<StructDef*>(symbol->declaration);
        if (!st || !st->default_field)
            return false;
        MemberInfo member = findMemberInStruct(*st, *st->default_field);
        if (!member.found || !member.type || member.is_function) {
            return false;
        }
        TypeView field_type = resolveTypeView(view(member.type), symbol->name);
        return sameType(field_type, value);
    };

    if (matchesDefaultField(from, to) || matchesDefaultField(to, from)) {
        return true;
    }

    for (const auto& mod : from.modifiers) {
        if (mod == TypeModifier::Kind::FuncPtr && to.modifiers.empty()) {
            TypeView value = from;
            value.modifiers.clear();
            return sameType(value, to);
        }
    }

    if (from.modifiers.size() == 1 &&
        from.modifiers[0] == TypeModifier::Kind::Reference &&
        to.modifiers.empty()) {
        TypeView value = from;
        value.modifiers.clear();
        return sameType(value, to);
    }

    if (to.modifiers.size() == 1 &&
        to.modifiers[0] == TypeModifier::Kind::Reference &&
        from.modifiers.empty()) {
        TypeView value = from;
        value.modifiers.push_back(TypeModifier::Kind::Reference);
        return sameType(value, to);
    }

    if (to.modifiers.size() == 1 &&
        to.modifiers[0] == TypeModifier::Kind::Reference &&
        from.modifiers.empty()) {
        TypeView value = to;
        value.modifiers.clear();
        return sameType(from, value);
    }

    return false;
}

bool SemanticAnalyzer::sameType(const TypeView& a, const TypeView& b) const {
    if (!a.valid || !b.valid) return false;
    if (a.bit_width != b.bit_width) return false;
    if (a.modifiers != b.modifiers) return false;
    if (a.base != b.base) return false;

    if (a.is_coroutine && b.is_coroutine) {
        const auto& af = *a.function;
        const auto& bf = *b.function;
        if (af.parameters.size() != bf.parameters.size())
            return false;
        for (size_t i = 0; i < af.parameters.size(); ++i) {
            if (!sameType(af.parameters[i], bf.parameters[i]))
                return false;
        }
    }
    return true;
}

bool SemanticAnalyzer::sameType(Type* a, Type* b) const {
    return sameType(view(a), view(b));
}

bool SemanticAnalyzer::isBuiltin(const std::string& name) const {
    static const std::unordered_set<std::string> builtins = {
        "char", "short", "unshort", "int", "long", "unint", "unlong",
        "float", "flong", "bool", "void",
        "usize", "isize", "funcptr"
    };
    return builtins.find(name) != builtins.end();
}

int SemanticAnalyzer::integerRank(const std::string& type) const {
    if (type == "char") return 1;
    if (type == "short") return 2;
    if (type == "int") return 3;
    if (type == "long") return 4;
    if (type == "unshort") return 2;
    if (type == "unint") return 3;
    if (type == "unlong") return 4;
    return -1;
}

bool SemanticAnalyzer::isSignedInteger(const std::string& type) const {
    return type == "char" || type == "short" || type == "int" || type == "long";
}

bool SemanticAnalyzer::isUnsignedInteger(const std::string& type) const {
    return type == "unint" || type == "unshort" || type == "unlong";
}

bool SemanticAnalyzer::isNumeric(const TypeView& type) const {
    if (!type.modifiers.empty()) {
        TypeView value = type;
        value.modifiers.clear();
        return isNumeric(value);
    }
    if (!type.valid || !type.modifiers.empty()) return false;
    return type.base == "char" || type.base == "short" || type.base == "int" || type.base == "long" ||
           type.base == "float" || type.base == "flong" || type.base == "unshort" || type.base == "unint" ||
           type.base == "unlong" || type.base == "usize" || type.base == "isize";
}

bool SemanticAnalyzer::isIntegral(const TypeView& type) const {
    if (!type.modifiers.empty()) {
        TypeView value = type;
        value.modifiers.clear();
        return isIntegral(value);
    }
    if (!type.valid || !type.modifiers.empty()) return false;
    return type.base == "char" || type.base == "short" || type.base == "int" || type.base == "long" ||
           type.base == "unshort" || type.base == "unint" || type.base == "unlong" ||
           type.base == "usize" || type.base == "isize";
}

bool SemanticAnalyzer::isBoolean(const TypeView& type) const {
    return type.valid && type.modifiers.empty() && type.base == "bool";
}

bool SemanticAnalyzer::isPointerLike(const TypeView& type) const {
    if (!type.valid || type.modifiers.empty()) return false;
    const auto m = type.modifiers.back();
    return m == TypeModifier::Kind::Pointer ||
           m == TypeModifier::Kind::Reference ||
           m == TypeModifier::Kind::FuncPtr;
}

bool SemanticAnalyzer::isVoid(const TypeView& type) const {
    return type.valid && type.modifiers.empty() && type.base == "void";
}

bool SemanticAnalyzer::isNone(const TypeView& type) const {
    return type.valid && type.base == "none";
}

/*bool SemanticAnalyzer::isAssignable(const TypeView& lhs, const TypeView& rhs) const {
    if (!lhs.valid || !rhs.valid) return false;

    if (lhs.modifiers.empty() && !lhs.base.empty() && !rhs.modifiers.empty()) {
        if (SemanticSymbol* lhs_sym = resolveSymbol(lhs.base)) {
            if (lhs_sym->kind == SymbolKind::Interface) {
                TypeView rhs_val = rhs;
                rhs_val.modifiers.pop_back();
                if (rhs_val.modifiers.empty()) {
                    if (SemanticSymbol* rhs_sym = resolveSymbol(rhs_val.base)) {
                        if (auto* st = dynamic_cast<StructDef*>(rhs_sym->declaration)) {
                            if (st->base && resolveSymbol(qualifiedName(*st->base)) == lhs_sym) {
                                return true;
                            }
                        }
                    }
                }
            }
        }
    }

    if (canConvert(lhs, rhs)) return true;
    if (sameType(lhs, rhs)) return true;
    if (lhs.modifiers.size() == 1 && lhs.modifiers.back() == TypeModifier::Kind::Pointer &&
        rhs.modifiers.empty() && lhs.base == rhs.base) {
        return true;
    }
    if ((isNone(rhs) || (rhs.valid && rhs.base == "null")) && isPointerLike(lhs)) return true;
    return false;
}*/

bool SemanticAnalyzer::isAssignable(const TypeView& lhs, const TypeView& rhs) const {
    if (!lhs.valid || !rhs.valid) return false;

    auto implementsInterface = [this](const std::string& struct_name, const SemanticSymbol* iface_sym) -> bool {
        if (!iface_sym || iface_sym->kind != SymbolKind::Interface) return false;
        SemanticSymbol* st_sym = resolveSymbol(struct_name);
        if (!st_sym) return false;
        auto* st = dynamic_cast<StructDef*>(st_sym->declaration);
        if (!st || !st->base || st->base->parts.empty()) return false;
        return resolveSymbol(qualifiedName(*st->base)) == iface_sym;
    };

    // Kasus 1: Interface nilai (misal `BaseInterface b` atau parameter `void f(BaseInterface b)`)
    // menerima pointer ke struct implementor (`Derived*`) atau nilai struct implementor (`Derived`).
    if (lhs.modifiers.empty() && !lhs.base.empty()) {
        if (SemanticSymbol* lhs_sym = resolveSymbol(lhs.base)) {
            if (lhs_sym->kind == SymbolKind::Interface) {
                if (rhs.modifiers.size() == 1 && rhs.modifiers.back() == TypeModifier::Kind::Pointer) {
                    if (implementsInterface(rhs.base, lhs_sym)) return true;
                }
                if (rhs.modifiers.empty()) {
                    if (implementsInterface(rhs.base, lhs_sym)) return true;
                }
            }
        }
    }

    // Kasus 2: Interface pointer (`BaseInterface* pb` atau parameter `void f(BaseInterface* pb)`)
    // menerima pointer ke struct implementor (`Derived*`) atau pointer-ke-pointer (`Derived**`).
    if (lhs.modifiers.size() == 1 && lhs.modifiers.back() == TypeModifier::Kind::Pointer && !lhs.base.empty()) {
        if (SemanticSymbol* lhs_sym = resolveSymbol(lhs.base)) {
            if (lhs_sym->kind == SymbolKind::Interface) {
                if (rhs.modifiers.size() == 1 && rhs.modifiers.back() == TypeModifier::Kind::Pointer &&
                    implementsInterface(rhs.base, lhs_sym)) {
                    return true;
                }
                if (rhs.modifiers.size() == 2 &&
                    rhs.modifiers[0] == TypeModifier::Kind::Pointer &&
                    rhs.modifiers[1] == TypeModifier::Kind::Pointer &&
                    implementsInterface(rhs.base, lhs_sym)) {
                    return true;
                }
            }
        }
    }

    if (canConvert(lhs, rhs)) return true;
    if (sameType(lhs, rhs)) return true;
    if (lhs.modifiers.size() == 1 && lhs.modifiers.back() == TypeModifier::Kind::Pointer &&
        rhs.modifiers.empty() && lhs.base == rhs.base) {
        return true;
    }
    if ((isNone(rhs) || (rhs.valid && rhs.base == "null")) && isPointerLike(lhs)) return true;
    return false;
}


bool SemanticAnalyzer::validateTypeBase(const std::string& name, const Node* where, bool allow_void) {
    if (name.empty()) {
        error(where, "missing type name");
        return false;
    }
    if (name == "void") {
        if (!allow_void) {
            error(where, "void is not allowed here");
            return false;
        }
        return true;
    }
    if (isBuiltin(name)) return true;
    SemanticSymbol* symbol = resolveSymbol(name);
    if (!symbol) {
        error(where, "unknown type '" + name + "'");
        return false;
    }

    const size_t sep = symbol->name.rfind("::");
    if (sep != std::string::npos) {
        const std::string owner = symbol->name.substr(0, sep);
        if (!accessAllowed(symbol->visibility, owner)) {
            error(where, "type '" + name + "' is private");
            return false;
        }
    }

    if (symbol->kind != SymbolKind::Struct &&
        symbol->kind != SymbolKind::Enum &&
        symbol->kind != SymbolKind::Interface &&
        symbol->kind != SymbolKind::Union &&
        symbol->kind != SymbolKind::ForwardStruct) {
        error(where, "'" + name + "' is not a type");
        return false;
    }
    return true;
}

bool SemanticAnalyzer::validateType(Type* type, const Node* where, bool allow_void) {
    if (!type) {
        error(where, "missing type");
        return false;
    }

    if (!type->base || type->base->parts.empty()) {
        error(where, "missing type base");
        return false;
    }

    bool ok = validateTypeBase(qualifiedName(*type->base), where, allow_void);
    for (auto& mod : type->modifiers) {
        if (mod.kind == TypeModifier::Kind::FuncPtr) {
            if (!mod.func_return) {
                error(where, "function pointer is missing return type");
                ok = false;
            } else {
                ok = validateType(mod.func_return.get(), where, true) && ok;
            }
            for (auto& p : mod.func_params) {
                if (!p) { ok = false; continue; }
                ok = validateType(p.get(), where, false) && ok;
            }
            if (mod.throws_type)
                ok = validateType(mod.throws_type.get(), where, false) && ok;
        }
    }
    return ok;
}

bool SemanticAnalyzer::requireBoolean(const TypeView& type, const Node* node, const char* context) {
    if (isBoolean(type)) return true;
    error(node, std::string(context) + " requires bool, got " + typeString(type));
    return false;
}

bool SemanticAnalyzer::requireNumeric(const TypeView& type, const Node* node, const char* context) {
    if (isNumeric(type)) return true;
    error(node, std::string(context) + " requires a numeric type, got " + typeString(type));
    return false;
}

bool SemanticAnalyzer::requireIntegral(const TypeView& type, const Node* node, const char* context) {
    if (isIntegral(type)) return true;
    error(node, std::string(context) + " requires an integral type, got " + typeString(type));
    return false;
}

SemanticAnalyzer::TypeView SemanticAnalyzer::analyzeLiteral(Literal* literal) {
    TypeView t;
    if (!literal) return t;
    t.valid = true;
    switch (literal->kind) {
        case Literal::Kind::Number: t.base = "int"; break;
        case Literal::Kind::Float: t.base = "float"; break;
        case Literal::Kind::Hex: t.base = "int"; break;
        case Literal::Kind::Binary: t.base = "int"; break;
        case Literal::Kind::Char: t.base = "char"; break;
        case Literal::Kind::String:
        case Literal::Kind::RawString:
            t.base = "char";
            t.modifiers.push_back(TypeModifier::Kind::Pointer);
            break;
        case Literal::Kind::True:
        case Literal::Kind::False:
            t.base = "bool";
            break;
        case Literal::Kind::Null:
            t.base = "null";
            break;
        case Literal::Kind::None:
            t.base = "none";
            break;
    }
    return t;
}

SemanticAnalyzer::TypeView SemanticAnalyzer::analyzeExpr(Expr* expr) {
    TypeView invalid;
    if (!expr) return invalid;
    switch (expr->kind) {
        case Expr::Kind::Literal:
            return analyzeLiteral(expr->literal.get());

        case Expr::Kind::Try: {
            if (function_stack_.empty() || function_stack_.back().catch_depth == 0) {
                error(expr, "'try' can only be used inside a 'do ... catch' block");
            }
            if (!expr->try_expr.expr) {
                error(expr, "'try' requires an expression");
                return invalid;
            }

            Expr* inner = expr->try_expr.expr.get();
            TypeView result = analyzeExpr(inner);

            bool is_throwing_target = false;
            std::string target_name = "<expression>";

            if (inner->kind == Expr::Kind::Postfix && !inner->postfix.ops.empty()) {
                int call_pos = -1;
                for (int i = static_cast<int>(inner->postfix.ops.size()) - 1; i >= 0; --i) {
                    if (inner->postfix.ops[i].kind == Expr::PostfixOp::Kind::Call) {
                        call_pos = i;
                        break;
                    }
                }

                if (call_pos > 0) {
                    const auto& access_op = inner->postfix.ops[call_pos - 1];
                    if (access_op.kind == Expr::PostfixOp::Kind::MemberAccess ||
                        access_op.kind == Expr::PostfixOp::Kind::Arrow ||
                        access_op.kind == Expr::PostfixOp::Kind::SafeArrow) {
                        target_name = access_op.name;
                        TypeView owner_type = analyzeExpr(inner->postfix.base.get());

                        for (int i = 0; i < call_pos - 1 && owner_type.valid; ++i) {
                            const auto& op = inner->postfix.ops[i];
                            if (op.kind == Expr::PostfixOp::Kind::Arrow ||
                                op.kind == Expr::PostfixOp::Kind::SafeArrow) {
                                if (!owner_type.modifiers.empty() &&
                                    (owner_type.modifiers.back() == TypeModifier::Kind::Pointer ||
                                     owner_type.modifiers.back() == TypeModifier::Kind::Reference)) {
                                    owner_type.modifiers.pop_back();
                                }
                                MemberInfo m = findMember(owner_type, op.name);
                                if (m.found && !m.is_function && m.type) {
                                    owner_type = resolveTypeView(view(m.type), owner_type.base);
                                    owner_type.array_size = m.array_size;
                                    owner_type.is_array = !owner_type.array_size.empty();
                                } else {
                                    owner_type = invalid;
                                }
                            } else if (op.kind == Expr::PostfixOp::Kind::MemberAccess) {
                                MemberInfo m = findMember(owner_type, op.name);
                                if (m.found && !m.is_function && m.type) {
                                    owner_type = resolveTypeView(view(m.type), owner_type.base);
                                    owner_type.array_size = m.array_size;
                                    owner_type.is_array = !owner_type.array_size.empty();
                                } else {
                                    owner_type = invalid;
                                }
                            } else if (op.kind == Expr::PostfixOp::Kind::Index) {
                                if (!owner_type.array_size.empty()) {
                                    owner_type.array_size.erase(owner_type.array_size.begin());
                                    if (owner_type.array_size.empty()) owner_type.is_array = false;
                                } else if (owner_type.unsized_array || owner_type.is_array) {
                                    owner_type.is_array = false;
                                } else if (!owner_type.modifiers.empty() &&
                                           (owner_type.modifiers.back() == TypeModifier::Kind::Pointer ||
                                            owner_type.modifiers.back() == TypeModifier::Kind::Reference)) {
                                    owner_type.modifiers.pop_back();
                                } else {
                                    owner_type = invalid;
                                }
                            }
                        }

                        if (owner_type.valid) {
                            if (access_op.kind == Expr::PostfixOp::Kind::Arrow ||
                                access_op.kind == Expr::PostfixOp::Kind::SafeArrow) {
                                if (!owner_type.modifiers.empty() &&
                                    (owner_type.modifiers.back() == TypeModifier::Kind::Pointer ||
                                     owner_type.modifiers.back() == TypeModifier::Kind::Reference)) {
                                    owner_type.modifiers.pop_back();
                                }
                            }
                            MemberInfo m = findMember(owner_type, access_op.name);
                            if (m.found && m.is_function && m.function) {
                                is_throwing_target = m.function->is_throws ||
                                                     (m.function->throws_type != nullptr);
                            }
                        }
                    }
                } else if (call_pos == 0 &&
                           inner->postfix.base &&
                           inner->postfix.base->kind == Expr::Kind::Ident &&
                           inner->postfix.base->ident) {
                    target_name = qualifiedName(*inner->postfix.base->ident);
                    if (SemanticSymbol* sym = resolveSymbol(target_name)) {
                        if (sym->function_signature) {
                            is_throwing_target = sym->function_signature->is_throws ||
                                                 (sym->function_signature->throws_type != nullptr);
                        } else {
                            is_throwing_target = sym->is_throws;
                        }
                    }
                }
            }

            if (!is_throwing_target) {
                error(expr, "'try' can only be applied to a call to a throws function, '" +
                            target_name + "' does not declare throws");
            }

            return result;
        }

        case Expr::Kind::Group:
            return expr->group.expr ? analyzeExpr(expr->group.expr.get()) : invalid;

        case Expr::Kind::Ident: {
            if (!expr->ident) return invalid;
            if (expr->ident->is_absolute) {
                const std::string name = qualifiedName(*expr->ident);
                SemanticSymbol* symbol = symbols_.lookupGlobal(name);

                if (!symbol && name.find("::") == std::string::npos) {
                    std::string ns = currentNamespace();
                    while (!ns.empty()) {
                        if (auto* ns_sym = symbols_.lookupGlobal(ns + "::" + name)) {
                            symbol = ns_sym;
                            break;
                        }
                        const size_t pos = ns.rfind("::");
                        if (pos == std::string::npos) break;
                        ns.erase(pos);
                    }
                }

                if (!symbol) {
                    error(expr, "unknown global identifier '" + name + "'");
                    return invalid;
                }

                if (symbol->kind != SymbolKind::Variable) {
                    error(expr, "absolute scope '::' expects a global variable");
                    return invalid;
                }

                if (symbol->state == SymbolState::Moved) {
                    error(expr, "use of moved global value '" + name + "'");
                    return invalid;
                }

                if (!symbol->type) {
                    error(expr, "global symbol '" + name + "' has no type");
                    return invalid;
                }

                return view(symbol->type);
            }

            const std::string name = qualifiedName(*expr->ident);
            if (name == "this") {
                if (current_struct_.empty()) {
                    error(expr, "'this' is only valid inside a struct member context");
                    return invalid;
                }
                TypeView t;
                t.base = current_struct_;
                t.valid = true;
                t.modifiers.push_back(TypeModifier::Kind::Reference);
                return t;
            }

            SemanticSymbol* symbol = resolveSymbol(name);
            if (!symbol) {
                error(expr, "unknown identifier '" + name + "'");
                return invalid;
            }

            if (symbol->kind == SymbolKind::Function ||
                symbol->kind == SymbolKind::ForwardFunction) {
                TypeView t;
                t.base = "funcptr";
                t.valid = true;
                t.modifiers.push_back(TypeModifier::Kind::FuncPtr);
                return t;
            }

            if (symbol->kind == SymbolKind::Struct ||
                symbol->kind == SymbolKind::Interface ||
                symbol->kind == SymbolKind::Enum ||
                symbol->kind == SymbolKind::Union ||
                symbol->kind == SymbolKind::Namespace) {
                TypeView t;
                t.base = symbol->qualified_name.empty() ? symbol->name : symbol->qualified_name;
                t.valid = true;
                return t;
            }

            if (symbol->kind == SymbolKind::EnumItem) {
                auto* en = dynamic_cast<EnumDef*>(symbol->declaration);
                if (!en) {
                    error(expr, "enum item '" + name + "' has no enum declaration");
                    return invalid;
                }
                TypeView t;
                const size_t sep = symbol->name.rfind("::");
                if (sep != std::string::npos) {
                    t.base = symbol->name.substr(0, sep);
                } else {
                    t.base = qualifiedName(en->name);
                }
                t.valid = true;
                return t;
            }

            if (symbol->state == SymbolState::Moved) {
                error(expr, "use of moved value '" + name + "'");
                return invalid;
            }

            if (!symbol->type) {
                if (symbol->kind == SymbolKind::Function || symbol->kind == SymbolKind::ForwardFunction)
                    return {};
                error(expr, "symbol '" + name + "' has no type");
                return invalid;
            }
            return view(symbol->type);
        }

        case Expr::Kind::Unary:
            return analyzeUnary(expr);

        case Expr::Kind::Binary:
            return analyzeBinary(expr);

        case Expr::Kind::Assign:
            return analyzeAssign(expr);

        case Expr::Kind::Ternary:
            return analyzeTernary(expr);

        case Expr::Kind::Postfix:
            return analyzePostfix(expr);

        case Expr::Kind::Cast:
            return analyzeCast(expr);

        case Expr::Kind::New:
            return analyzeNew(expr);
        
        case Expr::Kind::Lambda:
        case Expr::Kind::Move: {
            Expr* target_expr = expr->unary.expr.get();
            TypeView t = analyzeExpr(target_expr);
            if (!t.valid) return invalid;
            if (!isLValue(target_expr)) {
                error(expr, "move requires an lvalue");
                return invalid;
            }
            if (SemanticSymbol* sym = symbolForLValue(target_expr)) {
                if (sym->state == SymbolState::Moved) {
                    error(expr, "cannot move already-moved value '" + sym->name + "'");
                    return invalid;
                }
                sym->state = SymbolState::Moved;
            }
            return t;
        }

        case Expr::Kind::Intrinsic: {
            if (expr->intrinsic.name == "sizeof") {
                if (!expr->intrinsic.type) {
                    error(expr, "'sizeof' requires a type");
                    return invalid;
                }
                validateType(expr->intrinsic.type.get(), expr, true);
                for (auto& dim : expr->intrinsic.type->array_dims) {
                    if (dim) {
                        TypeView dt = analyzeLiteral(dim.get());
                        requireIntegral(dt, dim.get(), "array dimension");
                    }
                }
                TypeView sz_type;
                sz_type.base = "long";
                sz_type.valid = true;
                return sz_type;
            }
            if (expr->intrinsic.type) {
                validateType(expr->intrinsic.type.get(), expr, true);
            }
            if (expr->intrinsic.name == "syscall") {
                for (auto& arg : expr->intrinsic.args) {
                    analyzeExpr(arg.get());
                }
                if (expr->intrinsic.type) {
                    return view(expr->intrinsic.type.get());
                }
                TypeView ret;
                ret.base = "int";
                ret.valid = true;
                return ret;
            }
            error(expr, "unknown intrinsic instruction '" + expr->intrinsic.name + "'");
            return invalid;
        }

        case Expr::Kind::StructInit:
            return analyzeStructInit(expr);

        case Expr::Kind::ArrayLiteral: {
            std::vector<int> dims;
            dims.push_back(static_cast<int>(expr->array_items.size()));
            return analyzeArrayLiteral(expr, dims);
        }
    }
    return invalid;
}

SemanticAnalyzer::TypeView SemanticAnalyzer::analyzeUnary(Expr* expr) {
    if (expr->unary.op == UnaryOp::Move) {
        Expr* target_expr = expr->unary.expr.get();
        TypeView t = analyzeExpr(target_expr);
        if (!t.valid) return t;
        if (!isLValue(target_expr)) {
            error(expr, "move requires an lvalue");
            return t;
        }
        if (SemanticSymbol* sym = symbolForLValue(target_expr)) {
            if (sym->state == SymbolState::Moved) {
                error(expr, "cannot move already-moved value '" + sym->name + "'");
                return t;
            }
            sym->state = SymbolState::Moved;
        }
        return t;
    }

    TypeView t = analyzeExpr(expr->unary.expr.get());
    if (!t.valid) return t;
    switch (expr->unary.op) {
        case UnaryOp::Neg:
            requireNumeric(t, expr, "unary '-'");
            return t;
        case UnaryOp::Not:
            requireBoolean(t, expr, "unary 'not'");
            return t;
        case UnaryOp::BitNot:
            requireIntegral(t, expr, "bitwise '~'");
            return t;
        case UnaryOp::Deref: {
            if (t.modifiers.empty()) {
                error(expr, "cannot dereference non-pointer type " + typeString(t));
                return {};
            }
            const auto last = t.modifiers.back();
            if (last != TypeModifier::Kind::Pointer && last != TypeModifier::Kind::Reference) {
                error(expr, "cannot dereference this type");
                return {};
            }
            t.modifiers.pop_back();
            return t;
        }
        case UnaryOp::Ref:
            if (!isLValue(expr->unary.expr.get()))
                error(expr, "reference operator requires an lvalue");
            t.modifiers.push_back(TypeModifier::Kind::Pointer);
            t.valid = true;
            return t;
        case UnaryOp::Move:
            return t;
    }
    return t;
}

SemanticAnalyzer::TypeView SemanticAnalyzer::analyzeBinary(Expr* expr) {
    TypeView lhs = analyzeExpr(expr->binary.lhs.get());
    TypeView rhs = analyzeExpr(expr->binary.rhs.get());
    if (!lhs.valid || !rhs.valid) return {};

    switch (expr->binary.op) {
        case BinaryOp::Add:
        case BinaryOp::Sub:
        case BinaryOp::Mul:
        case BinaryOp::Div:
        case BinaryOp::Mod:
            requireNumeric(lhs, expr, "arithmetic operator");
            requireNumeric(rhs, expr, "arithmetic operator");
            if (!canConvert(lhs, rhs)) {
                error(expr, "arithmetic operands must have matching types: " +
                    typeString(lhs) + " and " + typeString(rhs));
                return {};
            }
            return lhs;
        case BinaryOp::Eq:
        case BinaryOp::Ne:
            if (!isAssignable(lhs, rhs) && !isAssignable(rhs, lhs))
                error(expr, "comparison operands are incompatible: " + typeString(lhs) +
                    " and " + typeString(rhs));
            return TypeView{ "bool", {}, {}, nullptr, true, false };
        case BinaryOp::Lt:
        case BinaryOp::Lte:
        case BinaryOp::Gt:
        case BinaryOp::Gte:
            requireNumeric(lhs, expr, "relational operator");
            requireNumeric(rhs, expr, "relational operator");
            if (!canConvert(lhs, rhs) && !canConvert(rhs, lhs) && !sameType(lhs, rhs)) {
                error(expr, "relational operands must have compatible types: " +
                    typeString(lhs) + " and " + typeString(rhs));
                return {};
            }
            return TypeView{ "bool", {}, {}, nullptr, true, false };
        case BinaryOp::And:
        case BinaryOp::Or:
        case BinaryOp::Xor:
            requireBoolean(lhs, expr, "logical operator");
            requireBoolean(rhs, expr, "logical operator");
            return TypeView{ "bool", {}, {}, nullptr, true, false };
        case BinaryOp::BitAnd:
        case BinaryOp::BitOr:
        case BinaryOp::BitXor:
        case BinaryOp::Shl:
        case BinaryOp::Shr:
            requireIntegral(lhs, expr, "bitwise operator");
            requireIntegral(rhs, expr, "bitwise operator");
            if (!canConvert(lhs, rhs) && !canConvert(rhs, lhs))
                error(expr, "bitwise operands must have matching types");
            return lhs;
        case BinaryOp::Coalesce:
            if (!isPointerLike(lhs)) {
                error(expr, "left operand of coalesce must be pointer-like");
                return {};
            }
            if (!isAssignable(lhs, rhs) && !isNone(rhs))
                error(expr, "coalesce operands are incompatible");
            return lhs;
        case BinaryOp::In:
            if (!rhs.valid) return {};
            return TypeView{ "bool", {}, {}, nullptr, true, false };
    }
    return {};
}

SemanticAnalyzer::TypeView SemanticAnalyzer::analyzeAssign(Expr* expr) {
    if (!isLValue(expr->assign.lhs.get())) {
        error(expr, "left side of assignment must be an lvalue");
        return {};
    }

    SemanticSymbol* lhs_sym = symbolForLValue(expr->assign.lhs.get());
    TypeView lhs;
    if (lhs_sym && lhs_sym->state == SymbolState::Moved) {
        // Re-assigning to a moved variable restores it to a valid state after checking rhs.
        lhs = lhs_sym->type ? view(lhs_sym->type) : TypeView{};
    } else {
        lhs = analyzeExpr(expr->assign.lhs.get());
    }

    const bool is_explicit_move =
        expr->assign.rhs &&
        (expr->assign.rhs->kind == Expr::Kind::Move ||
         (expr->assign.rhs->kind == Expr::Kind::Unary && expr->assign.rhs->unary.op == UnaryOp::Move));

    TypeView rhs = analyzeExpr(expr->assign.rhs.get());
    if (!lhs.valid || !rhs.valid) return {};

    if (std::find(lhs.qualifiers.begin(), lhs.qualifiers.end(), TypeQualifier::Const) != lhs.qualifiers.end()) {
        error(expr, "cannot assign to const value");
        return {};
    }
    if (rhs.valid && isNoCopyType(rhs) && !is_explicit_move) {
        error(expr->assign.rhs.get(), "cannot copy NoCopy pointer/value of type " +
            typeString(rhs) + "; use 'move' to transfer ownership");
        return {};
    }
    if (!isAssignable(lhs, rhs)) {
        error(expr, "cannot assign " + typeString(rhs) + " to " + typeString(lhs));
        return {};
    }
    if (lhs_sym)
        lhs_sym->state = SymbolState::Valid;

    if (expr->assign.op != AssignOp::Assign) {
        if (!isNumeric(lhs) || !isNumeric(rhs))
            error(expr, "compound assignment requires numeric operands");
    }
    return lhs;
}

SemanticAnalyzer::TypeView SemanticAnalyzer::analyzeTernary(Expr* expr) {
    TypeView c = analyzeExpr(expr->ternary.cond.get());
    requireBoolean(c, expr->ternary.cond.get(), "ternary condition");
    TypeView a = analyzeExpr(expr->ternary.then_expr.get());
    TypeView b = analyzeExpr(expr->ternary.else_expr.get());
    if (!sameType(a, b)) {
        error(expr, "ternary branches must have matching types");
        return {};
    }
    return a;
}

SemanticAnalyzer::TypeView SemanticAnalyzer::analyzeCast(Expr* expr) {
    analyzeExpr(expr->cast.base.get());
    if (!validateType(expr->cast.target.get(), expr, true)) return {};
    return view(expr->cast.target.get());
}

SemanticAnalyzer::TypeView SemanticAnalyzer::analyzeNew(Expr* expr) {
    if (!expr->new_expr.type) {
        if (expr->new_expr.alloc_size) {
            TypeView size = analyzeLiteral(expr->new_expr.alloc_size.get());
            requireIntegral(size, expr, "raw new allocation size");
            TypeView out;
            out.base = "char";
            out.modifiers.push_back(TypeModifier::Kind::Pointer);
            out.valid = true;
            return out;
        }
        error(expr, "new expression has no type");
        return {};
    }
    SemanticSymbol* symbol = resolveQualified(expr->new_expr.type);
    const std::string name = qualifiedName(expr->new_expr.type);
    if (!isBuiltin(name) && !symbol) {
        error(expr, "unknown type in new expression '" + name + "'");
        return {};
    }

    if (symbol &&
        (symbol->kind == SymbolKind::Struct ||
         symbol->kind == SymbolKind::ForwardStruct)) {
        auto* st = dynamic_cast<StructDef*>(symbol->declaration);
        if (!st) {
            error(expr, "cannot allocate incomplete type '" + name + "'");
            return {};
        }

        Constructor* ctor = nullptr;
        if (expr->new_expr.args.empty()) {
            if (st->default_ctor) {
                ctor = st->default_ctor.get();
            } else if (st->ctor && st->ctor->params.empty()) {
                ctor = st->ctor.get();
            } else if (st->ctor) {
                error(expr, "no default constructor available for '" + name + "'");
                return {};
            }
        } else {
            if (!st->ctor) {
                error(expr, "no matching constructor for '" + name + "'");
                return {};
            }
            ctor = st->ctor.get();
        }

        if (ctor) {
            if (ctor->params.size() != expr->new_expr.args.size()) {
                error(expr,
                    "constructor for '" + name + "' expects " +
                    std::to_string(ctor->params.size()) +
                    " argument(s), got " +
                    std::to_string(expr->new_expr.args.size()));
                return {};
            }

            for (size_t i = 0; i < expr->new_expr.args.size(); ++i) {
                const bool arg_moved =
                    expr->new_expr.args[i]->kind == Expr::Kind::Move ||
                    (expr->new_expr.args[i]->kind == Expr::Kind::Unary &&
                     expr->new_expr.args[i]->unary.op == UnaryOp::Move);
                TypeView actual = analyzeExpr(expr->new_expr.args[i].get());
                TypeView expected = view(ctor->params[i].type.get());
                if (actual.valid && isNoCopyType(actual) && !arg_moved) {
                    error(expr->new_expr.args[i].get(),
                        "cannot copy NoCopy argument " + std::to_string(i + 1) +
                        " of type " + typeString(actual) + "; use 'move'");
                }
                if (!isAssignable(expected, actual)) {
                    error(expr->new_expr.args[i].get(),
                        "constructor argument " + std::to_string(i + 1) +
                        " expects " + typeString(expected) +
                        ", got " + typeString(actual));
                }
            }
        }
    } else {
        for (auto& arg : expr->new_expr.args) {
            analyzeExpr(arg.get());
        }
    }

    for (auto& dim : expr->new_expr.array_dims) {
        TypeView t = analyzeExpr(dim.get());
        requireIntegral(t, dim.get(), "array dimension");
    }

    TypeView out;
    out.base = name;
    out.valid = true;
    out.modifiers.push_back(TypeModifier::Kind::Pointer);
    return out;
}

SemanticAnalyzer::TypeView SemanticAnalyzer::analyzeStructInit(
    Expr* expr,
    TypeView* expected
) {
    TypeView out;
    if (!expr) return out;

    TypeView local_expected;
    TypeView* target_expected = expected;
    if (!target_expected) {
        local_expected = view(expr->struct_init.type_name);
        target_expected = &local_expected;
    }

    SemanticSymbol* type_symbol = resolveSymbol(target_expected->base);
    auto* st = type_symbol
        ? dynamic_cast<StructDef*>(type_symbol->declaration)
        : nullptr;

    if (!st) {
        error(expr, "struct initializer requires a struct type, got " +
            typeString(*target_expected));
        return out;
    }

    std::unordered_set<std::string> initialized;
    for (auto& field : expr->struct_init.fields) {
        if (!field.second)
            continue;

        if (!field.first.has_value()) {
            error(field.second.get(), "struct initializer field is missing a name");
            continue;
        }

        const std::string& name = *field.first;
        if (!initialized.insert(name).second) {
            error(field.second.get(), "duplicate struct initializer field '" + name + "'");
            continue;
        }

        MemberInfo member = findMemberInStruct(*st, name);
        if (!member.found || !member.type || member.is_function) {
            error(field.second.get(), "unknown struct initializer field '" + name + "'");
            continue;
        }

        TypeView field_type = view(member.type);
        const bool field_moved =
            field.second->kind == Expr::Kind::Move ||
            (field.second->kind == Expr::Kind::Unary && field.second->unary.op == UnaryOp::Move);

        TypeView actual;
        if (field.second->kind == Expr::Kind::StructInit) {
            actual = analyzeStructInit(field.second.get(), &field_type);
        } else {
            actual = analyzeExpr(field.second.get());
        }

        if (actual.valid && isNoCopyType(actual) && !field_moved) {
            error(field.second.get(), "cannot copy NoCopy value of type " +
                typeString(actual) + " into field '" + name + "'; use 'move'");
        }

        if (!isAssignable(field_type, actual)) {
            error(field.second.get(),
                "cannot initialize struct field '" + name +
                "' of type " + typeString(field_type) +
                " with " + typeString(actual));
        }
    }

    out = *target_expected;
    return out;
}

SemanticAnalyzer::TypeView SemanticAnalyzer::analyzeArrayLiteral(
    Expr* expr,
    std::vector<int> dims
) {
    TypeView element_type;

    auto checkArray = [&](auto&& self, Expr* array, size_t depth) -> void {
        if (!array || array->kind != Expr::Kind::ArrayLiteral) {
            error(array, "expected nested array literal");
            return;
        }

        if (depth >= dims.size()) {
            error(array, "array literal has too many dimensions");
            return;
        }

        if (array->array_items.size() != static_cast<size_t>(dims[depth])) {
            error(array, "array literal size is not same with declaration");
        }

        for (auto& item : array->array_items) {
            if (depth + 1 < dims.size()) {
                self(self, item.get(), depth + 1);
                continue;
            }

            if (item->kind == Expr::Kind::ArrayLiteral) {
                error(item.get(), "array literal has too many dimensions");
                continue;
            }

            TypeView t = analyzeExpr(item.get());
            if (!t.valid)
                continue;

            if (!element_type.valid) {
                element_type = t;
            } else if (!sameType(element_type, t)) {
                error(item.get(), "array literal elements must have matching types");
            }
        }
    };

    checkArray(checkArray, expr, 0);
    return element_type;
}

SemanticAnalyzer::MemberInfo SemanticAnalyzer::findMemberInStruct(
    const StructDef& st, const std::string& name) const {
    MemberInfo result;
    for (auto& member : st.members) {
        if (auto* var = dynamic_cast<VarDecl*>(member.get())) {
            for (auto& item : var->items) {
                if (item.name == name) {
                    result.found = true;
                    result.type = var->type.get();
                    result.visibility = var->visibility;
                    result.is_static = var->is_static;
                    result.is_function = false;
                    result.array_size.clear();
                    for (const auto& dim : var->type->array_dims) {
                        if (dim && !dim->value.empty()) {
                            result.array_size.push_back(std::stoi(dim->value));
                        }
                    }
                    return result;
                }
            }
        }
        if (auto* fn = dynamic_cast<Function*>(member.get())) {
            if (qualifiedName(fn->name) == name ||
                (fn->name && fn->name->parts.size() == 1 && fn->name->parts[0] == name)) {
                result.found = true;
                result.function = fn;
                result.visibility = fn->visibility;
                result.is_static = fn->is_static;
                result.is_function = true;
                return result;
            }
        }
        if (auto* nested = dynamic_cast<StructDef*>(member.get())) {
            if (qualifiedName(nested->name) == name) {
                result.found = true;
                result.visibility = nested->visibility;
                return result;
            }
        }
    }

    if (st.base && !st.base->parts.empty()) {
        if (SemanticSymbol* base_sym = resolveSymbol(qualifiedName(*st.base))) {
            if (auto* iface = dynamic_cast<InterfaceDef*>(base_sym->declaration)) {
                for (const auto& f : iface->fields) {
                    if (f.name == name) {
                        result.found = true;
                        result.type = f.type.get();
                        result.visibility = Visibility::Public;
                        result.is_function = false;
                        return result;
                    }
                }
            }
        }
    }
    return result;
}

SemanticAnalyzer::MemberInfo SemanticAnalyzer::findMemberInUnion(
    const UnionDef& un, const std::string& name) const {
    MemberInfo result;
    for (auto& field : un.fields) {
        if (field.name == name) {
            result.found = true;
            result.type = field.type.get();
            result.visibility = un.visibility;
            return result;
        }
    }
    return result;
}

SemanticAnalyzer::MemberInfo SemanticAnalyzer::findMemberInEnum(
    const EnumDef& en, const std::string& name) const {
    MemberInfo result;
    for (auto& item : en.items) {
        if (item.name == name) {
            result.found = true;
            result.visibility = en.visibility;
            return result;
        }
    }
    return result;
}

SemanticAnalyzer::MemberInfo SemanticAnalyzer::findStaticMember(
    const std::string& type_name, const std::string& name) const {
    MemberInfo result;
    SemanticSymbol* s = resolveSymbol(type_name);
    if (!s || !s->declaration) return result;
    if (auto* st = dynamic_cast<StructDef*>(s->declaration))
        return findMemberInStruct(*st, name);
    if (auto* un = dynamic_cast<UnionDef*>(s->declaration))
        return findMemberInUnion(*un, name);
    if (auto* en = dynamic_cast<EnumDef*>(s->declaration))
        return findMemberInEnum(*en, name);
    return result;
}

SemanticAnalyzer::MemberInfo SemanticAnalyzer::findMember(
    const TypeView& base, const std::string& name) const {
    MemberInfo result;
    std::string type_name = base.base;
    SemanticSymbol* s = resolveSymbol(type_name);
    if (!s || !s->declaration) return result;
    if (auto* st = dynamic_cast<StructDef*>(s->declaration))
        return findMemberInStruct(*st, name);
    if (auto* un = dynamic_cast<UnionDef*>(s->declaration))
        return findMemberInUnion(*un, name);
    if (auto* iface = dynamic_cast<InterfaceDef*>(s->declaration)) {
        for (const auto& f : iface->fields) {
            if (f.name == name) {
                result.found = true;
                result.type = f.type.get();
                result.visibility = Visibility::Public;
                result.is_function = false;
                return result;
            }
        }
        for (const auto& m : iface->methods) {
            if (m.name == name) {
                result.found = true;
                result.type = m.return_types.get();
                result.visibility = Visibility::Public;
                result.is_function = true;

                static std::unordered_map<const InterfaceMethod*, std::unique_ptr<Function>> iface_fn_cache;
                auto& fn_ptr = iface_fn_cache[&m];
                if (!fn_ptr) {
                    auto fn = std::make_unique<Function>();
                    fn->name = std::make_unique<QualifiedName>();
                    fn->name->parts.push_back(m.name);
                    fn->return_types = cloneType(m.return_types.get());
fn->throws_type = cloneType(m.throws_type.get());
fn->is_const = m.is_const;
fn->is_throws = m.is_throws;
for (const auto& p : m.params) {
    Function::Param copy_p;
    copy_p.name = p.name;
    copy_p.type = cloneType(p.type.get());
    fn->params.push_back(std::move(copy_p));
}

                    fn_ptr = std::move(fn);
                }
                result.function = fn_ptr.get();
                return result;
            }
        }
        return result;
    }
    return result;
}

bool SemanticAnalyzer::accessAllowed(Visibility visibility, const std::string& owner) const {
    if (visibility == Visibility::Public) return true;
    return !owner.empty() && owner == current_struct_;
}

bool SemanticAnalyzer::checkFunctionCall(
    const SemanticSymbol& symbol,
    const std::vector<std::unique_ptr<Expr>>& args,
    const Node* node,
    TypeView& return_type) {
    if (!symbol.function_signature) {
        error(node, "symbol is not callable");
        return false;
    }
    const auto& sig = *symbol.function_signature;
    if (sig.parameters.size() != args.size()) {
        error(node, "function '" + symbol.name + "' expects " +
            std::to_string(sig.parameters.size()) + " argument(s), got " +
            std::to_string(args.size()));
        return false;
    }
    bool ok = true;
    for (size_t i = 0; i < args.size(); ++i) {
        const bool arg_moved =
            args[i]->kind == Expr::Kind::Move ||
            (args[i]->kind == Expr::Kind::Unary && args[i]->unary.op == UnaryOp::Move);
        TypeView actual = analyzeExpr(args[i].get());
        TypeView expected = view(sig.parameters[i]);
        if (actual.valid && isNoCopyType(actual) && !arg_moved) {
            error(args[i].get(), "cannot copy NoCopy argument " + std::to_string(i + 1) +
                " of type " + typeString(actual) + " in call to '" + symbol.name +
                "'; use 'move'");
            ok = false;
        }
        if (!isAssignable(expected, actual)) {
            error(args[i].get(), "argument " + std::to_string(i + 1) +
                " of '" + symbol.name + "' expects " + typeString(expected) +
                ", got " + typeString(actual));
            ok = false;
        }
    }
    return_type = view(sig.return_type);
    return ok;
}

bool SemanticAnalyzer::checkCall(
    const TypeView& callee,
    const std::vector<std::unique_ptr<Expr>>& args,
    const Node* node,
    TypeView& return_type) {
    (void)callee;
    (void)args;
    error(node, "expression is not callable");
    return_type = {};
    return false;
}

static std::optional<long long> getConstantIndex(const Expr* expr) {
    if (!expr) return std::nullopt;

    if (expr->kind == Expr::Kind::Literal &&
        expr->literal &&
        expr->literal->kind == Literal::Kind::Number) {
        try {
            size_t pos = 0;
            long long value = std::stoll(expr->literal->value, &pos);
            if (pos != expr->literal->value.size())
                return std::nullopt;
            return value;
        } catch (...) {
            return std::nullopt;
        }
    }

    if (expr->kind == Expr::Kind::Unary &&
        expr->unary.op == UnaryOp::Neg &&
        expr->unary.expr) {
        auto value = getConstantIndex(expr->unary.expr.get());
        if (value && *value != std::numeric_limits<long long>::min())
            return -*value;
    }

    return std::nullopt;
}

SemanticAnalyzer::TypeView SemanticAnalyzer::analyzePostfix(Expr* expr) {
    TypeView current;
    SemanticSymbol* pending_symbol = nullptr;
    Function* pending_function = nullptr;
    std::string pending_owner;

    if (expr->postfix.base &&
        expr->postfix.base->kind == Expr::Kind::Ident &&
        expr->postfix.base->ident) {
        const std::string base_name = qualifiedName(*expr->postfix.base->ident);

        if (base_name == "this") {
            current = analyzeExpr(expr->postfix.base.get());
        } else {
            pending_symbol = resolveSymbol(base_name);

            if (pending_symbol &&
                pending_symbol->state == SymbolState::Moved)
                error(expr, "use of moved value '" + base_name + "'");

            if (pending_symbol &&
                pending_symbol->kind != SymbolKind::Function &&
                pending_symbol->kind != SymbolKind::ForwardFunction) {
                current = view(pending_symbol->type);

                if (pending_symbol->kind == SymbolKind::Variable) {
                    if (auto* decl = dynamic_cast<VarDecl*>(pending_symbol->declaration)) {
                        std::string item_name = pending_symbol->name;
                        const auto pos = item_name.rfind("::");
                        if (pos != std::string::npos) {
                            item_name = item_name.substr(pos + 2);
                        }
                        for (const auto& item : decl->items) {
                            if (item.name != item_name) continue;
                            current.array_size.clear();
                            for (const auto& dim : decl->type->array_dims) {
                                if (dim && !dim->value.empty()) {
                                    current.array_size.push_back(std::stoi(dim->value));
                                }
                            }
                            break;
                        }
                    }
                }

                if (pending_symbol->kind == SymbolKind::Struct ||
                    pending_symbol->kind == SymbolKind::Interface ||
                    pending_symbol->kind == SymbolKind::Enum ||
                    pending_symbol->kind == SymbolKind::Union) {
                    current.base = pending_symbol->qualified_name.empty()
                        ? pending_symbol->name
                        : pending_symbol->qualified_name;
                    current.valid = true;
                }
            }
        }
    } else {
        current = analyzeExpr(expr->postfix.base.get());
    }

    for (auto& op : expr->postfix.ops) {
        switch (op.kind) {
            case Expr::PostfixOp::Kind::MemberAccess: {
                if (!current.valid) {
                    error(expr, "member access requires a value with a known type");
                    return {};
                }
                MemberInfo m = findMember(current, op.name);
                if (!m.found) {
                    error(expr, "type '" + typeString(current) + "' has no member '" + op.name + "'");
                    return {};
                }
                if (!accessAllowed(m.visibility, current.base)) {
                    error(expr, "member '" + op.name + "' is private");
                    return {};
                }

                const std::string member_owner = current.base;
                pending_symbol = nullptr;
                pending_function = m.function;
                pending_owner = current.base;
                current = m.is_function ? TypeView{} : resolveTypeView(view(m.type), member_owner);
                if (!m.is_function) {
                    current.array_size = m.array_size;
                    current.is_array = !current.array_size.empty();
                }
                break;
            }

            case Expr::PostfixOp::Kind::Arrow: {
                if (current.modifiers.empty() ||
                    (current.modifiers.back() != TypeModifier::Kind::Pointer &&
                     current.modifiers.back() != TypeModifier::Kind::Reference)) {
                    error(expr, "'" + op.name + "' requires a pointer/reference base");
                    return {};
                }
                current.modifiers.pop_back();
                MemberInfo m = findMember(current, op.name);
                if (!m.found) {
                    error(expr, "type '" + typeString(current) + "' has no member '" + op.name + "'");
                    return {};
                }
                if (!accessAllowed(m.visibility, current.base)) {
                    error(expr, "member '" + op.name + "' is private");
                    return {};
                }
                pending_symbol = nullptr;
                pending_function = m.function;
                pending_owner = current.base;
                current = m.is_function ? TypeView{} : resolveTypeView(view(m.type), pending_owner);
                if (!m.is_function) {
                    current.array_size = m.array_size;
                    current.is_array = !current.array_size.empty();
                }
                break;
            }

            case Expr::PostfixOp::Kind::SafeArrow: {
                if (current.modifiers.empty() ||
                    (current.modifiers.back() != TypeModifier::Kind::Pointer &&
                     current.modifiers.back() != TypeModifier::Kind::Reference)) {
                    error(expr, "'" + op.name + "' requires a pointer/reference base");
                    return {};
                }
                current.modifiers.pop_back();
                MemberInfo m = findMember(current, op.name);
                if (!m.found) {
                    error(expr, "type '" + typeString(current) + "' has no member '" + op.name + "'");
                    return {};
                }
                if (!accessAllowed(m.visibility, current.base)) {
                    error(expr, "member '" + op.name + "' is private");
                    return {};
                }
                pending_symbol = nullptr;
                pending_function = m.function;
                pending_owner = current.base;
                current = m.is_function ? TypeView{} : view(m.type);
                if (!m.is_function) {
                    current.array_size = m.array_size;
                    current.is_array = !current.array_size.empty();
                }
                break;
            }

            case Expr::PostfixOp::Kind::Call: {
                TypeView ret;
                SemanticSymbol* call_symbol = pending_symbol;

                if (call_symbol &&
                    (call_symbol->kind == SymbolKind::Struct ||
                     call_symbol->kind == SymbolKind::ForwardStruct)) {
                    auto* st = dynamic_cast<StructDef*>(call_symbol->declaration);
                    if (!st) {
                        error(expr, "cannot construct incomplete type '" + call_symbol->name + "'");
                        return {};
                    }

                    Constructor* ctor = nullptr;
                    if (op.args.empty() && st->default_ctor) {
                        ctor = st->default_ctor.get();
                    } else if (st->ctor) {
                        ctor = st->ctor.get();
                    }

                    if (!ctor) {
                        if (!op.args.empty()) {
                            error(expr, "no matching constructor for type '" + call_symbol->name + "'");
                            return {};
                        }
                    } else {
                        if (ctor->params.size() != op.args.size()) {
                            error(expr,
                                "constructor for '" + call_symbol->name +
                                "' expects " + std::to_string(ctor->params.size()) +
                                " argument(s), got " + std::to_string(op.args.size()));
                            return {};
                        }

                        bool valid_args = true;
                        for (size_t i = 0; i < op.args.size(); ++i) {
                            const bool arg_moved =
                                op.args[i]->kind == Expr::Kind::Move ||
                                (op.args[i]->kind == Expr::Kind::Unary &&
                                 op.args[i]->unary.op == UnaryOp::Move);
                            TypeView actual = analyzeExpr(op.args[i].get());
                            TypeView expected = view(ctor->params[i].type.get());
                            if (actual.valid && isNoCopyType(actual) && !arg_moved) {
                                error(op.args[i].get(),
                                    "cannot copy NoCopy argument " + std::to_string(i + 1) +
                                    " of type " + typeString(actual) + "; use 'move'");
                                valid_args = false;
                            }
                            if (!isAssignable(expected, actual)) {
                                error(op.args[i].get(),
                                    "constructor argument " + std::to_string(i + 1) +
                                    " expects " + typeString(expected) +
                                    ", got " + typeString(actual));
                                valid_args = false;
                            }
                        }
                        if (!valid_args)
                            return {};
                    }

                    ret.base = call_symbol->qualified_name.empty()
                        ? call_symbol->name
                        : call_symbol->qualified_name;
                    ret.valid = true;
                    current = ret;
                    pending_symbol = nullptr;
                    pending_function = nullptr;
                    pending_owner.clear();
                    break;
                }

                if (expr->postfix.base &&
                    expr->postfix.base->kind == Expr::Kind::Ident &&
                    expr->postfix.base->ident) {
                    const std::string name = qualifiedName(*expr->postfix.base->ident);
                    SemanticSymbol* resolved = resolveSymbol(name);
                    if (resolved &&
                        (resolved->kind == SymbolKind::Function ||
                         resolved->kind == SymbolKind::ForwardFunction)) {
                        call_symbol = resolved;
                    }
                }

                if (pending_function) {
                    SemanticSymbol callable;
                    callable.name = pending_owner + "::" +
                        (pending_function->name && !pending_function->name->parts.empty()
                            ? pending_function->name->parts.back() : "function");
                    callable.kind = SymbolKind::Function;
                    callable.function_signature = std::make_unique<FunctionSignature>();
                    callable.function_signature->return_type = pending_function->return_types.get();
                    callable.function_signature->throws_type = pending_function->throws_type.get();
                    callable.function_signature->is_const = pending_function->is_const;
                    callable.function_signature->is_noreturn = pending_function->is_noreturn;
                    callable.function_signature->is_throws = pending_function->is_throws;
                    for (auto& p : pending_function->params)
                        if (p.type) callable.function_signature->parameters.push_back(p.type.get());
                    checkFunctionCall(callable, op.args, expr, ret);
                } else if (call_symbol &&
                           (call_symbol->kind == SymbolKind::Function ||
                            call_symbol->kind == SymbolKind::ForwardFunction)) {
                    checkFunctionCall(*call_symbol, op.args, expr, ret);
                } else if (pending_symbol && pending_symbol->type) {
                    const Type* fn_type = pending_symbol->type;
                    const TypeModifier* fn_mod = nullptr;
                    for (auto it = fn_type->modifiers.rbegin(); it != fn_type->modifiers.rend(); ++it) {
                        if (it->kind == TypeModifier::Kind::FuncPtr) {
                            fn_mod = &*it;
                            break;
                        }
                    }
                    if (!fn_mod) {
                        error(expr, "expression is not callable");
                        return {};
                    }
                    if (fn_mod->func_params.size() != op.args.size()) {
                        error(expr, "function pointer expects " +
                            std::to_string(fn_mod->func_params.size()) + " argument(s), got " +
                            std::to_string(op.args.size()));
                        return {};
                    }
                    bool ok = true;
                    for (size_t i = 0; i < op.args.size(); ++i) {
                        const bool arg_moved =
                            op.args[i]->kind == Expr::Kind::Move ||
                            (op.args[i]->kind == Expr::Kind::Unary &&
                             op.args[i]->unary.op == UnaryOp::Move);
                        TypeView actual = analyzeExpr(op.args[i].get());
                        TypeView expected = view(fn_mod->func_params[i].get());
                        if (actual.valid && isNoCopyType(actual) && !arg_moved) {
                            error(op.args[i].get(),
                                "cannot copy NoCopy argument " + std::to_string(i + 1) +
                                " of type " + typeString(actual) + "; use 'move'");
                            ok = false;
                        }
                        if (!isAssignable(expected, actual)) {
                            error(op.args[i].get(),
                                "argument " + std::to_string(i + 1) +
                                " of function pointer expects " + typeString(expected) +
                                ", got " + typeString(actual));
                            ok = false;
                        }
                    }
                    if (fn_mod->func_return) ret = view(fn_mod->func_return.get());
                    else {
                        error(expr, "function pointer is missing return type");
                        ok = false;
                    }
                    if (!ok) return {};
                } else {
                    error(expr, "expression is not callable");
                    return {};
                }

                ret = resolveTypeView(ret, pending_owner);
                current = ret;
                pending_symbol = nullptr;
                pending_function = nullptr;
                pending_owner.clear();
                break;
            }

            case Expr::PostfixOp::Kind::Index: {
                TypeView idx = analyzeExpr(op.index.get());
                if (!idx.valid)
                    return {};
                requireIntegral(idx, op.index.get(), "index expression");

                if (!current.array_size.empty()) {
                    auto index = getConstantIndex(op.index.get());
                    const int size = current.array_size.front();
                    if (index && (*index < 0 || *index >= size)) {
                        error(expr, "array index out of bounds");
                        return {};
                    }
                    current.array_size.erase(current.array_size.begin());
                    if (current.array_size.empty()) {
                        current.is_array = false;
                    }
                    break;
                }

                if (current.unsized_array || current.is_array) {
                    current.is_array = false;
                    break;
                }

                if (!current.modifiers.empty() &&
                    (current.modifiers.back() == TypeModifier::Kind::Pointer ||
                     current.modifiers.back() == TypeModifier::Kind::Reference)) {
                    current.modifiers.pop_back();
                    break;
                }

                error(expr, "indexing requires an array, pointer, or reference");
                return {};
            }
        }
    }
    return current;
}

bool SemanticAnalyzer::isLValue(Expr* expr) const {
    if (!expr) return false;
    if (expr->kind == Expr::Kind::Ident) return true;
    if (expr->kind == Expr::Kind::Postfix) {
        if (expr->postfix.ops.empty()) return false;
        const auto k = expr->postfix.ops.back().kind;
        return k == Expr::PostfixOp::Kind::MemberAccess ||
               k == Expr::PostfixOp::Kind::Arrow ||
               k == Expr::PostfixOp::Kind::SafeArrow ||
               k == Expr::PostfixOp::Kind::Index;
    }
    if (expr->kind == Expr::Kind::Unary && expr->unary.op == UnaryOp::Deref)
        return true;
    return false;
}

SemanticSymbol* SemanticAnalyzer::symbolForLValue(Expr* expr) const {
    if (!expr || expr->kind != Expr::Kind::Ident || !expr->ident) return nullptr;
    return resolveSymbol(qualifiedName(*expr->ident));
}

bool SemanticAnalyzer::checkReturn(Stmt& stmt) {
    if (function_stack_.empty()) {
        error(&stmt, "return outside function");
        return false;
    }
    if (function_stack_.back().is_noreturn) {
        error(&stmt, "noreturn function cannot return normally");
        return false;
    }
    TypeView expected = view(function_stack_.back().return_type);
    TypeView actual;
    const bool ret_moved =
        stmt.return_values &&
        (stmt.return_values->kind == Expr::Kind::Move ||
         (stmt.return_values->kind == Expr::Kind::Unary &&
          stmt.return_values->unary.op == UnaryOp::Move));

    if (stmt.return_values) actual = analyzeExpr(stmt.return_values.get());
    if (isVoid(expected)) {
        if (stmt.return_values)
            error(&stmt, "void function cannot return a value");
        return true;
    }
    if (!stmt.return_values) {
        error(&stmt, "non-void function must return a value");
        return false;
    }
    if (actual.valid && isNoCopyType(actual) && !ret_moved) {
        error(stmt.return_values.get(), "cannot copy NoCopy return value of type " +
            typeString(actual) + "; use 'move'");
        return false;
    }
    if (!isAssignable(expected, actual)) {
        error(&stmt, "return type mismatch: expected " + typeString(expected) +
            ", got " + typeString(actual));
        return false;
    }
    return true;
}

bool SemanticAnalyzer::checkThrow(Stmt& stmt) {
    if (function_stack_.empty()) {
        error(&stmt, "throw outside function");
        return false;
    }
    TypeView thrown = analyzeExpr(stmt.throw_stmt.expr.get());
    FunctionContext& ctx = function_stack_.back();
    if (!ctx.is_throws && !ctx.throws_type && ctx.catch_depth == 0) {
        error(&stmt, "function does not declare throws and there is no active catch");
        return false;
    }
    if (ctx.throws_type && !isAssignable(view(ctx.throws_type), thrown)) {
        error(&stmt, "thrown type " + typeString(thrown) +
            " does not match throws type " + typeString(ctx.throws_type));
        return false;
    }
    return true;
}

bool SemanticAnalyzer::checkDrop(Stmt& stmt) {
    TypeView value = analyzeExpr(stmt.drop_stmt.expr.get());
    if (!value.valid) return false;
    if (auto* s = symbolForLValue(stmt.drop_stmt.expr.get())) {
        if (s->state == SymbolState::Moved) {
            error(&stmt, "cannot drop moved value '" + s->name + "'");
            return false;
        }
        s->state = SymbolState::Moved;
    }
    return true;
}

bool SemanticAnalyzer::checkWipe(Stmt& stmt) {
    TypeView value = analyzeExpr(stmt.wipe_stmt.expr.get());
    if (!value.valid) return false;
    return true;
}

bool SemanticAnalyzer::checkLabel(Stmt& stmt) {
    auto symbol = std::make_unique<SemanticSymbol>();
    symbol->name = stmt.label;
    symbol->kind = SymbolKind::Label;
    symbol->declaration = &stmt;
    symbol->is_defined = true;
    return declareSymbol(std::move(symbol), &stmt);
}

bool SemanticAnalyzer::checkJump(Stmt& stmt) {
    if (stmt.jump_target.empty()) {
        error(&stmt, "empty jump target");
        return false;
    }
    return true;
}
