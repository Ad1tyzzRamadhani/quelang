#include "ast.hpp"
#include <memory>
#include <vector>
#include <string>
#include <unordered_set>
#include <unordered_map>
#include <stdexcept>

class LoweringEngine {
private:
    Type* current_return_type = nullptr;
    std::string current_func_name_;
    std::unordered_set<std::string> throwing_functions;
    int err_var_counter = 0;
    int coalesce_counter = 0;
    int label_counter = 0;
    int temp_var_counter = 0;
    std::unordered_map<std::string, bool> struct_has_dtor_;

    struct LocalVarInfo {
        std::string name;
        std::string structType;
    };
    std::vector<std::vector<LocalVarInfo>> scope_dtor_stack_;
    struct NamespaceContext {
        std::string prefix;
        std::unordered_set<std::string> symbols;
    };

    struct FuncParamIfaceInfo {
        std::string ifaceName;
        bool isPtr = false;
    };

    std::unordered_map<std::string, std::vector<FuncParamIfaceInfo>> func_param_ifaces_;
    std::unordered_map<std::string, FuncParamIfaceInfo> func_return_iface_types_;
    int iface_tmp_counter_ = 0;

    std::string nextIfaceTmpName(const std::string& prefix = "__iface_tmp_") {
        return prefix + std::to_string(iface_tmp_counter_++);
    }

    FuncParamIfaceInfo classifyInterfaceType(const Type* t) const {
        FuncParamIfaceInfo info;
        if (!t || !t->base || t->base->parts.empty()) return info;

        std::string joined;
        for (size_t i = 0; i < t->base->parts.size(); ++i) {
            if (i > 0) joined += "_";
            joined += t->base->parts[i];
        }

        std::string ifaceName;
        if (!isInterfaceTypeName(joined, ifaceName)) {
            if (!isInterfaceTypeName(t->base->parts.back(), ifaceName)) {
                return info;
            }
        }

        info.ifaceName = ifaceName;
        info.isPtr = isPointerLikeType(t);
        return info;
    }

    void recordFunctionInterfaceMetadata(const std::string& fnName, Function* fn) {
        if (!fn || fnName.empty()) return;

        std::vector<FuncParamIfaceInfo> paramIfaces;
        for (const auto& p : fn->params) {
            paramIfaces.push_back(classifyInterfaceType(p.type.get()));
        }
        func_param_ifaces_[fnName] = std::move(paramIfaces);

        FuncParamIfaceInfo retInfo = classifyInterfaceType(fn->return_types.get());
        if (!retInfo.ifaceName.empty()) {
            func_return_iface_types_[fnName] = retInfo;
        }
    }

    std::unique_ptr<Stmt> buildFatPtrTempAndAssignStmts(
        const std::string& tmpName,
        const std::string& ifaceName,
        const std::string& implStruct,
        std::unique_ptr<Expr> rawImplExpr
    ) const {
        auto blk = std::make_unique<Stmt>();
        blk->kind = Stmt::Kind::Block;

        // 1. Bentuk__FatPtr __iface_tmp_N;
        VarDecl decl;
        decl.type = makeNamedValueType(ifaceName + "__FatPtr");
        VarDecl::Item item;
        item.name = tmpName;
        decl.items.push_back(std::move(item));

        auto declStmt = std::make_unique<Stmt>();
        declStmt->kind = Stmt::Kind::VarDecl;
        declStmt->var_decl = std::move(decl);
        blk->block.stmts.push_back(std::move(declStmt));

        // Pastikan pointer ke implementor
        std::unique_ptr<Expr> dataPtr = std::move(rawImplExpr);
        if (!isExprAlreadyPointer(dataPtr.get())) {
            auto refExpr = std::make_unique<Expr>();
            refExpr->kind = Expr::Kind::Unary;
            refExpr->unary.op = UnaryOp::Ref;
            refExpr->unary.expr = std::move(dataPtr);
            dataPtr = std::move(refExpr);
        }

        // 2. __iface_tmp_N.data = <dataPtr>
        auto setData = std::make_unique<Expr>();
        setData->kind = Expr::Kind::Assign;
        setData->assign.op = AssignOp::Assign;

        auto lhsData = std::make_unique<Expr>();
        lhsData->kind = Expr::Kind::Postfix;
        lhsData->postfix.base = makeIdentExpr(tmpName, false);
        Expr::PostfixOp dataOp;
        dataOp.kind = Expr::PostfixOp::Kind::MemberAccess;
        dataOp.name = "data";
        lhsData->postfix.ops.push_back(std::move(dataOp));

        setData->assign.lhs = std::move(lhsData);
        setData->assign.rhs = std::move(dataPtr);

        auto stData = std::make_unique<Stmt>();
        stData->kind = Stmt::Kind::ExprStmt;
        stData->expr_stmt = std::move(setData);
        blk->block.stmts.push_back(std::move(stData));

        // 3. __iface_tmp_N.vtable = &<Struct>_<Iface>_vtable
        auto setVt = std::make_unique<Expr>();
        setVt->kind = Expr::Kind::Assign;
        setVt->assign.op = AssignOp::Assign;

        auto lhsVt = std::make_unique<Expr>();
        lhsVt->kind = Expr::Kind::Postfix;
        lhsVt->postfix.base = makeIdentExpr(tmpName, false);
        Expr::PostfixOp vtOp;
        vtOp.kind = Expr::PostfixOp::Kind::MemberAccess;
        vtOp.name = "vtable";
        lhsVt->postfix.ops.push_back(std::move(vtOp));

        auto vtRef = std::make_unique<Expr>();
        vtRef->kind = Expr::Kind::Unary;
        vtRef->unary.op = UnaryOp::Ref;
        vtRef->unary.expr = makeIdentExpr(implStruct + "_" + ifaceName + "_vtable", true);

        setVt->assign.lhs = std::move(lhsVt);
        setVt->assign.rhs = std::move(vtRef);

        auto stVt = std::make_unique<Stmt>();
        stVt->kind = Stmt::Kind::ExprStmt;
        stVt->expr_stmt = std::move(setVt);
        blk->block.stmts.push_back(std::move(stVt));

        return blk;
    }

    void collectAndLowerInterfaceCallArgs(Expr* expr, std::vector<std::unique_ptr<Stmt>>& prefixStmts) {
        if (!expr) return;

        switch (expr->kind) {
            case Expr::Kind::Unary:
            case Expr::Kind::Move:
                collectAndLowerInterfaceCallArgs(expr->unary.expr.get(), prefixStmts);
                break;
            case Expr::Kind::Try:
                collectAndLowerInterfaceCallArgs(expr->try_expr.expr.get(), prefixStmts);
                break;
            case Expr::Kind::Group:
                collectAndLowerInterfaceCallArgs(expr->group.expr.get(), prefixStmts);
                break;
            case Expr::Kind::Cast:
                collectAndLowerInterfaceCallArgs(expr->cast.base.get(), prefixStmts);
                break;
            case Expr::Kind::Binary:
                collectAndLowerInterfaceCallArgs(expr->binary.lhs.get(), prefixStmts);
                collectAndLowerInterfaceCallArgs(expr->binary.rhs.get(), prefixStmts);
                break;
            case Expr::Kind::Assign:
                collectAndLowerInterfaceCallArgs(expr->assign.lhs.get(), prefixStmts);
                collectAndLowerInterfaceCallArgs(expr->assign.rhs.get(), prefixStmts);
                break;
            case Expr::Kind::Ternary:
                collectAndLowerInterfaceCallArgs(expr->ternary.cond.get(), prefixStmts);
                collectAndLowerInterfaceCallArgs(expr->ternary.then_expr.get(), prefixStmts);
                collectAndLowerInterfaceCallArgs(expr->ternary.else_expr.get(), prefixStmts);
                break;
            case Expr::Kind::Postfix: {
                collectAndLowerInterfaceCallArgs(expr->postfix.base.get(), prefixStmts);

                std::string fnName;
                if (expr->postfix.base &&
                    expr->postfix.base->kind == Expr::Kind::Ident &&
                    expr->postfix.base->ident &&
                    !expr->postfix.base->ident->parts.empty()) {
                    fnName = expr->postfix.base->ident->parts.back();
                }

                for (auto& op : expr->postfix.ops) {
                    if (op.index) collectAndLowerInterfaceCallArgs(op.index.get(), prefixStmts);

                    if (op.kind == Expr::PostfixOp::Kind::Call) {
                        auto it = func_param_ifaces_.find(fnName);
                        for (size_t i = 0; i < op.args.size(); ++i) {
                            collectAndLowerInterfaceCallArgs(op.args[i].get(), prefixStmts);
                            if (it == func_param_ifaces_.end() || i >= it->second.size()) continue;

                            const auto& pInfo = it->second[i];
                            if (pInfo.ifaceName.empty()) continue;

                            std::string argStruct = inferExprStructType(op.args[i].get());
                            if (argStruct.empty() ||
                                argStruct == pInfo.ifaceName + "__FatPtr" ||
                                argStruct == pInfo.ifaceName + "_VTable") {
                                continue;
                            }

                            std::string resolvedSt = resolveKnownStructName(argStruct);
                            if (!resolvedSt.empty()) argStruct = resolvedSt;

                            std::string tmpName = nextIfaceTmpName();
                            auto tmpBlock = buildFatPtrTempAndAssignStmts(
                                tmpName,
                                pInfo.ifaceName,
                                argStruct,
                                std::move(op.args[i])
                            );
                            for (auto& s : tmpBlock->block.stmts) {
                                prefixStmts.push_back(std::move(s));
                            }

                            op.args[i] = pInfo.isPtr
                                ? makeRefExpr(tmpName)
                                : makeIdentExpr(tmpName, false);
                        }
                    } else {
                        for (auto& a : op.args) {
                            collectAndLowerInterfaceCallArgs(a.get(), prefixStmts);
                        }
                    }
                }
                break;
            }
            default:
                break;
        }
    }

    struct StructFieldMeta {
        std::string name;
        std::string mangledType;
        bool isPtr = false;
        size_t arrayCount = 1;
    };

    struct FieldMeta {
        std::string typeName;
        bool isPtr = false;
        size_t arrayCount = 1;
    };

    std::unordered_map<std::string, std::vector<FieldMeta>> union_fields_;
    std::unordered_map<std::string, size_t> enum_sizes_;

    struct InterfaceMethodMeta {
        std::string name;
        std::string mangledReturnType;
        std::vector<std::string> paramTypes;
        bool is_const = false;
        bool is_throws = false;
    };

    struct InterfaceMeta {
        std::string name;
        std::vector<UnionDef::Field> fields;
        std::vector<InterfaceMethodMeta> methods;
    };

    std::unordered_map<std::string, InterfaceMeta> interfaces_;
    std::unordered_map<std::string, std::string> struct_parent_iface_;
    std::unordered_map<std::string, std::string> var_interface_types_;
    std::unordered_set<std::string> emitted_iface_support_;

    std::vector<NamespaceContext> ns_stack_;
    std::unordered_set<std::string> ns_vars_;
    std::unordered_map<std::string, std::unordered_set<std::string>> ns_all_symbols_;
    std::vector<std::unordered_set<std::string>> local_scopes_;

    std::unordered_map<std::string, std::unordered_set<std::string>> struct_methods_;
    std::unordered_map<std::string, bool> struct_has_ctor_;
    std::unordered_map<std::string, std::vector<StructFieldMeta>> struct_fields_;
    std::unordered_map<std::string, std::string> var_struct_types_;
    std::unordered_map<std::string, std::string> func_return_struct_types_;
    std::unordered_map<std::string, std::string> pointer_struct_vars_;

    void lowerExpr(Expr* expr);
    void lowerStmt(Stmt* stmt);
    void lowerFunction(Function* func);

    std::string nextErrVarName() {
        return "__err_slot_" + std::to_string(err_var_counter++);
    }

    std::string nextCoalesceVarName() {
        return "__coalesce_" + std::to_string(coalesce_counter++);
    }

    std::string nextTempObjName() {
        return "__tmp_obj_" + std::to_string(temp_var_counter++);
    }

    std::string currentNsPrefix() const {
        if (ns_stack_.empty()) return "";
        std::string p = ns_stack_[0].prefix;
        for (size_t i = 1; i < ns_stack_.size(); ++i) {
            p += "_" + ns_stack_[i].prefix;
        }
        return p;
    }

    bool isNamespaceVar(const std::string& name) const {
        return ns_vars_.count(name) > 0;
    }

    std::string qualifyNsName(const std::string& name) const {
        std::string p = currentNsPrefix();
        if (p.empty()) return name;
        if (name.rfind(p + "_", 0) == 0) return name;
        return p + "_" + name;
    }

    bool isShadowedByLocal(const std::string& name) const {
        for (auto it = local_scopes_.rbegin(); it != local_scopes_.rend(); ++it) {
            if (it->count(name)) return true;
        }
        return false;
    }

    size_t arrayElemCount(const Type* t) const {
        if (!t) return 1;
        size_t n = 1;
        for (const auto& d : t->array_dims) {
            if (d && !d->value.empty()) {
                try { n *= std::stoull(d->value); } catch (...) {}
            }
        }
        return n;
    }

    void collectUnionFields(UnionDef* un, const std::string& mangledName) {
        if (!un) return;
        auto& list = union_fields_[mangledName];
        list.clear();
        for (const auto& f : un->fields) {
            std::string ft = (f.type && f.type->base && !f.type->base->parts.empty())
                ? resolveQualifiedParts(f.type->base->parts) : "";
            list.push_back({ft, isPointerLikeType(f.type.get()), arrayElemCount(f.type.get())});
        }
    }

    std::unique_ptr<Expr> createDefaultReturnExpr(const Type* retType) const {
        if (!retType || !retType->base || retType->base->parts.empty()) {
            return makeNullLiteral();
        }
        const std::string& baseName = retType->base->parts.back();
        if (isPointerLikeType(retType) || baseName == "ptr") {
            return makeNullLiteral();
        }
        if (baseName == "bool") {
            auto b = std::make_unique<Expr>();
            b->kind = Expr::Kind::Literal;
            b->literal = std::make_unique<Literal>();
            b->literal->kind = Literal::Kind::False;
            b->literal->value = "false";
            return b;
        }
        if (baseName == "float" || baseName == "double" || baseName == "f32" ||
            baseName == "f64" || baseName == "flong") {
            auto f = std::make_unique<Expr>();
            f->kind = Expr::Kind::Literal;
            f->literal = std::make_unique<Literal>();
            f->literal->kind = Literal::Kind::Float;
            f->literal->value = "0.0";
            return f;
        }
        auto num = std::make_unique<Expr>();
        num->kind = Expr::Kind::Literal;
        num->literal = std::make_unique<Literal>();
        num->literal->kind = Literal::Kind::Number;
        num->literal->value = "0";
        return num;
    }


    size_t sizeofRaw(const std::string& name, bool isPtr, std::unordered_set<std::string>& seen) const {
        if (isPtr || name == "ptr") return 8;
        if (name == "bool" || name == "char" || name == "i8" || name == "byte") return 1;
        if (name == "short" || name == "unshort" || name == "i16") return 2;
        if (name == "int" || name == "unint" || name == "float" || name == "i32" || name == "f32") return 4;
        if (name == "long" || name == "unlong" || name == "flong" ||
            name == "i64" || name == "f64" || name == "isize" || name == "usize") return 8;

        if (enum_sizes_.count(name)) return enum_sizes_.at(name);
        if (!seen.insert(name).second) return 8;

        size_t res = 8;
        if (union_fields_.count(name)) {
            res = 1;
            for (const auto& f : union_fields_.at(name)) {
                size_t fs = sizeofRaw(f.typeName, f.isPtr, seen) * f.arrayCount;
                if (fs > res) res = fs;
            }
        } else {
            std::string sName = resolveKnownStructName(name);
            if (sName.empty()) sName = name;
            if (struct_fields_.count(sName)) {
                res = 0;
                for (const auto& f : struct_fields_.at(sName)) {
                    res += sizeofRaw(f.mangledType, f.isPtr, seen) * f.arrayCount;
                }
                if (res == 0) res = 1;
            }
        }

        seen.erase(name);
        return res;
    }

    size_t sizeofType(const Type* t) const {
        if (!t || !t->base || t->base->parts.empty()) return 8;
        std::unordered_set<std::string> seen;
        std::string name = resolveQualifiedParts(t->base->parts);
        return sizeofRaw(name, isPointerLikeType(t), seen) * arrayElemCount(t);
    }

    std::string resolveKnownStructName(const std::string& candidate) const {
        if (candidate.empty()) return "";
        if (struct_methods_.count(candidate) || struct_has_ctor_.count(candidate) || struct_fields_.count(candidate)) {
            return candidate;
        }
        std::string cur = currentNsPrefix();
        if (!cur.empty()) {
            std::string prefixed = (candidate.rfind(cur + "_", 0) == 0) ? candidate : (cur + "_" + candidate);
            if (struct_methods_.count(prefixed) || struct_has_ctor_.count(prefixed) || struct_fields_.count(prefixed)) {
                return prefixed;
            }
        }
        for (const auto& kv : struct_methods_) {
            const std::string& sName = kv.first;
            if (sName.size() > candidate.size() &&
                sName.compare(sName.size() - candidate.size() - 1, candidate.size() + 1, "_" + candidate) == 0) {
                return sName;
            }
        }
        for (const auto& kv : struct_has_ctor_) {
            const std::string& sName = kv.first;
            if (sName.size() > candidate.size() &&
                sName.compare(sName.size() - candidate.size() - 1, candidate.size() + 1, "_" + candidate) == 0) {
                return sName;
            }
        }
        for (const auto& kv : struct_fields_) {
            const std::string& sName = kv.first;
            if (sName.size() > candidate.size() &&
                sName.compare(sName.size() - candidate.size() - 1, candidate.size() + 1, "_" + candidate) == 0) {
                return sName;
            }
        }
        return "";
    }

    std::string resolveUnqualifiedInNs(const std::string& name) const {
        if (isShadowedByLocal(name)) return name;
        for (auto it = ns_stack_.rbegin(); it != ns_stack_.rend(); ++it) {
            if (it->symbols.count(name)) {
                if (name.rfind(it->prefix + "_", 0) == 0) return name;
                return it->prefix + "_" + name;
            }
        }
        std::string knownStruct = resolveKnownStructName(name);
        if (!knownStruct.empty()) return knownStruct;
        return name;
    }

    std::string resolveQualifiedParts(const std::vector<std::string>& parts) const {
        if (parts.empty()) return "";
        if (parts.size() == 1) {
            return resolveUnqualifiedInNs(parts[0]);
        }
        std::string joined = parts[0];
        for (size_t i = 1; i < parts.size(); ++i) {
            joined += "_" + parts[i];
        }
        std::string cur = currentNsPrefix();
        if (!cur.empty() && parts[0] != cur && joined.rfind(cur + "_", 0) != 0) {
            std::string curCandidate = cur + "_" + joined;
            if (ns_all_symbols_.count(parts[0]) && ns_all_symbols_.at(parts[0]).count(parts.back())) {
                return curCandidate;
            }
        }
        std::string knownStruct = resolveKnownStructName(joined);
        if (!knownStruct.empty()) return knownStruct;
        return joined;
    }

    bool endsWithReturnStmt(const Stmt* s) const {
        if (!s) return false;
        if (s->kind == Stmt::Kind::Return) return true;
        if (s->kind == Stmt::Kind::Block) {
            for (auto it = s->block.stmts.rbegin(); it != s->block.stmts.rend(); ++it) {
                if (!*it) continue;
                if ((*it)->kind == Stmt::Kind::Label) continue;
                return endsWithReturnStmt(it->get());
            }
            return false;
        }
        return false;
    }

    std::string resolveInterfaceFromExpr(const Expr* expr, bool& outIsPointerToFatPtr) const {
        outIsPointerToFatPtr = false;
        if (!expr) return "";

        if (expr->kind == Expr::Kind::Group && expr->group.expr) {
            return resolveInterfaceFromExpr(expr->group.expr.get(), outIsPointerToFatPtr);
        }

        if (expr->kind == Expr::Kind::Ident && expr->ident && !expr->ident->parts.empty()) {
            const std::string& name = expr->ident->parts.back();
            auto it = var_interface_types_.find(name);
            if (it != var_interface_types_.end()) {
                outIsPointerToFatPtr = pointer_struct_vars_.count(name) > 0;
                return it->second;
            }
        }

        if (expr->kind == Expr::Kind::Unary && expr->unary.op == UnaryOp::Deref && expr->unary.expr) {
            bool innerPtr = false;
            std::string iface = resolveInterfaceFromExpr(expr->unary.expr.get(), innerPtr);
            if (!iface.empty()) {
                // Jika *pb (pointer ke FatPtr), dereference menghasilkan nilai FatPtr
                outIsPointerToFatPtr = false;
                return iface;
            }
        }

        if (expr->kind == Expr::Kind::Postfix && expr->postfix.base) {
            bool curPtr = false;
            std::string curIface = resolveInterfaceFromExpr(expr->postfix.base.get(), curPtr);
            if (curIface.empty()) return "";

            for (const auto& op : expr->postfix.ops) {
                if (op.kind == Expr::PostfixOp::Kind::Index) {
                    // [N]Base -> elemen adalah FatPtr (curPtr tetap false)
                    // [N]Base* -> elemen adalah FatPtr* (curPtr jadi true)
                    continue;
                }
                break;
            }
            outIsPointerToFatPtr = curPtr;
            return curIface;
        }

        return "";
    }

    std::unique_ptr<Expr> buildFatPtrValueExpr(std::unique_ptr<Expr> targetExpr, bool isPointerToFatPtr) const {
        if (!targetExpr) return nullptr;
        if (!isPointerToFatPtr) {
            return targetExpr;
        }
        auto deref = std::make_unique<Expr>();
        deref->kind = Expr::Kind::Unary;
        deref->unary.op = UnaryOp::Deref;
        deref->unary.expr = std::move(targetExpr);
        return deref;
    }


    std::unique_ptr<Type> makeStructPointerType(const std::string& mangledStructName) const {
        auto t = std::make_unique<Type>();
        t->base = std::make_unique<QualifiedName>();
        t->base->parts.push_back(mangledStructName);
        t->base->is_absolute = false;

        TypeModifier ptrMod;
        ptrMod.kind = TypeModifier::Kind::Pointer;
        t->modifiers.push_back(std::move(ptrMod));
        return t;
    }

    std::unique_ptr<Type> makeStructValueType(const std::string& mangledStructName) const {
        auto t = std::make_unique<Type>();
        t->base = std::make_unique<QualifiedName>();
        t->base->parts.push_back(mangledStructName);
        t->base->is_absolute = false;
        return t;
    }

    void recordVarStructType(const std::string& varName, Type* type) {
        if (!type || !type->base || type->base->parts.empty()) return;

        std::string joined;
        for (size_t i = 0; i < type->base->parts.size(); ++i) {
            if (i > 0) joined += "_";
            joined += type->base->parts[i];
        }

        std::string resolvedBase = resolveKnownStructName(joined);
        if (resolvedBase.empty()) {
            resolvedBase = resolveKnownStructName(type->base->parts.back());
        }
        if (resolvedBase.empty()) {
            resolvedBase = resolveQualifiedParts(type->base->parts);
        }

        std::string ifaceName;
        if (!resolvedBase.empty() && isInterfaceTypeName(resolvedBase, ifaceName)) {
            if (!varName.empty()) {
                var_interface_types_[varName] = ifaceName;
            }
            type->base->parts = {ifaceName + "__FatPtr"};
            resolvedBase = ifaceName + "__FatPtr";
        }

        if (!varName.empty() && !resolvedBase.empty() &&
            resolvedBase != "int" && resolvedBase != "i32" && resolvedBase != "i64" &&
            resolvedBase != "char" && resolvedBase != "i8" && resolvedBase != "void" &&
            resolvedBase != "bool" && resolvedBase != "float" && resolvedBase != "double" &&
            resolvedBase != "ptr") {
            var_struct_types_[varName] = resolvedBase;
        }
        bool isPtrOrRef = false;
        for (const auto& mod : type->modifiers) {
            if (mod.kind == TypeModifier::Kind::Pointer ||
                mod.kind == TypeModifier::Kind::Reference) {
                isPtrOrRef = true;
                break;
            }
        }
        if (!varName.empty() && isPtrOrRef && !resolvedBase.empty()) {
            pointer_struct_vars_[varName] = resolvedBase;
        }
    }

    std::string getFieldStructType(const std::string& structName, const std::string& fieldName) const {
        std::string sName = resolveKnownStructName(structName);
        if (sName.empty()) sName = structName;
        auto it = struct_fields_.find(sName);
        if (it == struct_fields_.end()) return "";
        for (const auto& f : it->second) {
            if (f.name == fieldName) {
                std::string resolvedFieldType = resolveKnownStructName(f.mangledType);
                if (!resolvedFieldType.empty()) return resolvedFieldType;
                std::string nestedCandidate = sName + "_" + f.mangledType;
                std::string resolvedNested = resolveKnownStructName(nestedCandidate);
                if (!resolvedNested.empty()) return resolvedNested;
                return f.mangledType;
            }
        }
        return "";
    }

    std::string inferExprStructType(const Expr* expr) const {
        if (!expr) return "";

        if (expr->kind == Expr::Kind::Ident && expr->ident && !expr->ident->parts.empty()) {
            const std::string& name = expr->ident->parts.back();
            if (var_struct_types_.count(name)) {
                return var_struct_types_.at(name);
            }
            std::string known = resolveKnownStructName(name);
            if (!known.empty() && var_struct_types_.count(name)) {
                return known;
            }
        }

        if (expr->kind == Expr::Kind::Group && expr->group.expr) {
            return inferExprStructType(expr->group.expr.get());
        }

        if (expr->kind == Expr::Kind::Unary &&
            (expr->unary.op == UnaryOp::Deref || expr->unary.op == UnaryOp::Ref)) {
            return inferExprStructType(expr->unary.expr.get());
        }

        if (expr->kind == Expr::Kind::Cast && expr->cast.target &&
            expr->cast.target->base && !expr->cast.target->base->parts.empty()) {
            const std::string& tName = expr->cast.target->base->parts.back();
            std::string known = resolveKnownStructName(tName);
            return known.empty() ? tName : known;
        }

        if (expr->kind == Expr::Kind::StructInit && expr->struct_init.type_name &&
            expr->struct_init.type_name->base && !expr->struct_init.type_name->base->parts.empty()) {
            std::string joined;
            for (size_t i = 0; i < expr->struct_init.type_name->base->parts.size(); ++i) {
                if (i > 0) joined += "_";
                joined += expr->struct_init.type_name->base->parts[i];
            }
            std::string known = resolveKnownStructName(joined);
            if (!known.empty()) return known;
            return expr->struct_init.type_name->base->parts.back();
        }

        if (expr->kind == Expr::Kind::Postfix && expr->postfix.base) {
            std::string curStruct = inferExprStructType(expr->postfix.base.get());

            if (curStruct.empty() && expr->postfix.base->kind == Expr::Kind::Ident &&
                expr->postfix.base->ident && !expr->postfix.base->ident->parts.empty()) {
                std::string fnName = expr->postfix.base->ident->parts.back();
                if (!expr->postfix.ops.empty() && expr->postfix.ops[0].kind == Expr::PostfixOp::Kind::Call) {
                    if (func_return_struct_types_.count(fnName)) {
                        curStruct = func_return_struct_types_.at(fnName);
                    } else if (fnName.size() > 10 &&
                               fnName.rfind("_construct") == fnName.size() - 10) {
                        curStruct = fnName.substr(0, fnName.size() - 10);
                    }
                }
            }

            for (const auto& op : expr->postfix.ops) {
                if (op.kind == Expr::PostfixOp::Kind::MemberAccess ||
                    op.kind == Expr::PostfixOp::Kind::Arrow ||
                    op.kind == Expr::PostfixOp::Kind::SafeArrow) {
                    if (!curStruct.empty()) {
                        curStruct = getFieldStructType(curStruct, op.name);
                    }
                } else if (op.kind == Expr::PostfixOp::Kind::Call) {
                    if (!curStruct.empty()) {
                        std::string mangledCall = curStruct + "_" + op.name;
                        if (func_return_struct_types_.count(mangledCall)) {
                            curStruct = func_return_struct_types_.at(mangledCall);
                        } else {
                            curStruct = "";
                        }
                    }
                }
            }
            return curStruct;
        }

        return "";
    }

    bool isExprAlreadyPointer(const Expr* expr) const {
        if (!expr) return false;
        if (expr->kind == Expr::Kind::Group && expr->group.expr) {
            return isExprAlreadyPointer(expr->group.expr.get());
        }
        if (expr->kind == Expr::Kind::New) {
            return true;
        }
        if (expr->kind == Expr::Kind::Cast && expr->cast.target) {
            return isPointerLikeType(expr->cast.target.get());
        }
        if (expr->kind == Expr::Kind::Unary && expr->unary.op == UnaryOp::Ref) {
            return true;
        }
        if (expr->kind == Expr::Kind::Ident && expr->ident && !expr->ident->parts.empty()) {
            const std::string& name = expr->ident->parts.back();
            if (name == "this") return true;
            if (pointer_struct_vars_.count(name)) return true;
        }
        return false;
    }


    std::unique_ptr<Expr> makeReceiverPointerExpr(const Expr* receiver) const {
        auto cloned = cloneExpr(receiver);
        if (isExprAlreadyPointer(cloned.get())) {
            return cloned;
        }
        auto refExpr = std::make_unique<Expr>();
        refExpr->kind = Expr::Kind::Unary;
        refExpr->unary.op = UnaryOp::Ref;
        refExpr->unary.expr = std::move(cloned);
        return refExpr;
    }

    std::unique_ptr<Function> lowerConstructorToFunction(
        Constructor* ctor,
        const std::string& mangledStructName
    ) {
        if (!ctor) return nullptr;

        auto fn = std::make_unique<Function>();
        fn->file = ctor->file;
        fn->line_start = ctor->line_start;
        fn->column_start = ctor->column_start;
        fn->line_end = ctor->line_end;
        fn->column_end = ctor->column_end;
        fn->visibility = Visibility::Public;

        fn->name = std::make_unique<QualifiedName>();
        fn->name->parts = {mangledStructName + "_construct"};
        fn->name->is_absolute = false;

        fn->return_types = std::make_unique<Type>();
        fn->return_types->base = std::make_unique<QualifiedName>();
        fn->return_types->base->parts = {"void"};

        Function::Param thisParam;
        thisParam.type = makeStructPointerType(mangledStructName);
        thisParam.name = "this";
        thisParam.init = nullptr;
        fn->params.push_back(std::move(thisParam));

        for (auto& p : ctor->params) {
            Function::Param copiedParam;
            copiedParam.type = cloneType(p.type.get());
            copiedParam.name = p.name;
            copiedParam.init = cloneExpr(p.init.get());
            fn->params.push_back(std::move(copiedParam));
        }

        if (ctor->body) {
            fn->body = std::move(ctor->body);
        } else {
            fn->body = std::make_unique<Stmt>();
            fn->body->kind = Stmt::Kind::Block;
        }

        return fn;
    }

    void prepareStructMethod(Function* mfn, const std::string& mangledStructName) {
        if (!mfn || !mfn->name || mfn->name->parts.empty()) return;

        std::string rawMethodName = mfn->name->parts.back();
        std::string mangledMethodName = mangledStructName + "_" + rawMethodName;
        mfn->name->parts = {mangledMethodName};
        mfn->name->is_absolute = false;
        recordFunctionInterfaceMetadata(mangledMethodName, mfn);

        if (mfn->is_throws) {
            throwing_functions.insert(mangledMethodName);
            throwing_functions.insert(rawMethodName);
        }

        if (mfn->return_types && mfn->return_types->base && !mfn->return_types->base->parts.empty()) {
            std::string rJoined;
            for (size_t i = 0; i < mfn->return_types->base->parts.size(); ++i) {
                if (i > 0) rJoined += "_";
                rJoined += mfn->return_types->base->parts[i];
            }
            std::string retStruct = resolveKnownStructName(rJoined);
            if (!retStruct.empty()) {
                func_return_struct_types_[mangledMethodName] = retStruct;
            }
        }

        if (!mfn->is_static) {
            bool hasThisAlready = !mfn->params.empty() && mfn->params[0].name == "this";
            if (!hasThisAlready) {
                Function::Param thisParam;
                thisParam.type = makeStructPointerType(mangledStructName);
                thisParam.name = "this";
                thisParam.init = nullptr;
                mfn->params.insert(mfn->params.begin(), std::move(thisParam));
            }
        }
    }

    void collectStructTree(StructDef* st, const std::string& mangledStructName) {
        if (!st) return;
        struct_fields_[mangledStructName];

        for (auto& mem : st->members) {
            if (auto mfn = dynamic_cast<Function*>(mem.get())) {
                if (mfn->name && !mfn->name->parts.empty()) {
                    struct_methods_[mangledStructName].insert(mfn->name->parts.back());
                }
            } else if (auto nestedSt = dynamic_cast<StructDef*>(mem.get())) {
                if (nestedSt->name && !nestedSt->name->parts.empty()) {
                    std::string nestedMangled = mangledStructName + "_" + nestedSt->name->parts.back();
                    if (nestedSt->ctor || nestedSt->default_ctor) {
                        struct_has_ctor_[nestedMangled] = true;
                    }
                    collectStructTree(nestedSt, nestedMangled);
                }
            }
        }
        if (st->ctor || st->default_ctor) {
            struct_has_ctor_[mangledStructName] = true;
        }
        if (st->dtor) {
            struct_has_dtor_[mangledStructName] = true;
        }
        if (st->default_ctor) {
            struct_has_ctor_[mangledStructName] = true;
        }

        collectStructFields(st, mangledStructName);
    }

    std::unique_ptr<Function> lowerDestructorToFunction(
        Destructor* dtor,
        const std::string& mangledStructName
    ) {
        if (!dtor) return nullptr;

        auto fn = std::make_unique<Function>();
        fn->file = dtor->file;
        fn->line_start = dtor->line_start;
        fn->column_start = dtor->column_start;
        fn->line_end = dtor->line_end;
        fn->column_end = dtor->column_end;
        fn->visibility = Visibility::Public;

        fn->name = std::make_unique<QualifiedName>();
        fn->name->parts = {mangledStructName + "_destruct"};
        fn->name->is_absolute = false;

        fn->return_types = std::make_unique<Type>();
        fn->return_types->base = std::make_unique<QualifiedName>();
        fn->return_types->base->parts = {"void"};

        Function::Param thisParam;
        thisParam.type = makeStructPointerType(mangledStructName);
        thisParam.name = "this";
        thisParam.init = nullptr;
        fn->params.push_back(std::move(thisParam));

        if (dtor->body) {
            fn->body = std::move(dtor->body);
        } else {
            fn->body = std::make_unique<Stmt>();
            fn->body->kind = Stmt::Kind::Block;
        }

        return fn;
    }

    void lowerArrowInPostfix(Expr* expr) {
        if (!expr || expr->kind != Expr::Kind::Postfix || !expr->postfix.base) return;

        for (size_t i = 0; i < expr->postfix.ops.size(); ++i) {
            auto& op = expr->postfix.ops[i];
            if (op.kind == Expr::PostfixOp::Kind::Arrow ||
                op.kind == Expr::PostfixOp::Kind::SafeArrow) {
                if (i == 0) {
                    auto derefExpr = std::make_unique<Expr>();
                    derefExpr->kind = Expr::Kind::Unary;
                    derefExpr->unary.op = UnaryOp::Deref;
                    derefExpr->unary.expr = std::move(expr->postfix.base);
                    expr->postfix.base = std::move(derefExpr);
                } else {
                    auto subPostfix = std::make_unique<Expr>();
                    subPostfix->kind = Expr::Kind::Postfix;
                    subPostfix->postfix.base = std::move(expr->postfix.base);
                    for (size_t k = 0; k < i; ++k) {
                        subPostfix->postfix.ops.push_back(std::move(expr->postfix.ops[k]));
                    }

                    auto derefExpr = std::make_unique<Expr>();
                    derefExpr->kind = Expr::Kind::Unary;
                    derefExpr->unary.op = UnaryOp::Deref;
                    derefExpr->unary.expr = std::move(subPostfix);

                    expr->postfix.base = std::move(derefExpr);
                    expr->postfix.ops.erase(expr->postfix.ops.begin(),
                                            expr->postfix.ops.begin() + static_cast<long>(i));
                    i = 0;
                }
                expr->postfix.ops[0].kind = Expr::PostfixOp::Kind::MemberAccess;
            }
        }
    }

    void lowerForInStmt(Stmt* stmt) {
        if (!stmt || stmt->kind != Stmt::Kind::ForIn) return;

        bool hasVarType = (stmt->for_in_stmt.var_type != nullptr);
        std::unique_ptr<Type> varType = std::move(stmt->for_in_stmt.var_type);
        std::string varName = stmt->for_in_stmt.var_name;
        std::unique_ptr<Expr> iterableExpr = std::move(stmt->for_in_stmt.iterable);
        std::unique_ptr<Expr> whereCond = std::move(stmt->for_in_stmt.where_cond);
        std::unique_ptr<Stmt> loopBody = std::move(stmt->for_in_stmt.body);

        if (!iterableExpr) {
            throw std::runtime_error("Lowering error: 'for-in' loop is missing an iterable expression.");
        }

        std::string iterVar = "__iter_" + std::to_string(err_var_counter++);
        std::string limitVar = "__limit_" + std::to_string(err_var_counter++);

        lowerExpr(iterableExpr.get());

        auto desugaredBlock = std::make_unique<Stmt>();
        desugaredBlock->kind = Stmt::Kind::Block;

        bool isRangeCall = iterableExpr && iterableExpr->kind == Expr::Kind::Postfix &&
                           iterableExpr->postfix.base && iterableExpr->postfix.base->kind == Expr::Kind::Ident &&
                           iterableExpr->postfix.base->ident && !iterableExpr->postfix.base->ident->parts.empty() &&
                           iterableExpr->postfix.base->ident->parts.back() == "range";

        if (isRangeCall && !iterableExpr->postfix.ops.empty()) {
            auto& callOp = iterableExpr->postfix.ops[0];
            
            std::unique_ptr<Expr> startExpr;
            std::unique_ptr<Expr> endExpr;
            std::unique_ptr<Expr> stepExpr;

            if (callOp.args.size() == 1) {
                auto zeroLit = std::make_unique<Expr>();
                zeroLit->kind = Expr::Kind::Literal;
                zeroLit->literal = std::make_unique<Literal>();
                zeroLit->literal->kind = Literal::Kind::Number;
                zeroLit->literal->value = "0";
                startExpr = std::move(zeroLit);
                endExpr = cloneExpr(callOp.args[0].get());
            } else if (callOp.args.size() >= 2) {
                startExpr = cloneExpr(callOp.args[0].get());
                endExpr = cloneExpr(callOp.args[1].get());
            }

            if (callOp.args.size() >= 3) {
                stepExpr = cloneExpr(callOp.args[2].get());
            } else {
                auto oneLit = std::make_unique<Expr>();
                oneLit->kind = Expr::Kind::Literal;
                oneLit->literal = std::make_unique<Literal>();
                oneLit->literal->kind = Literal::Kind::Number;
                oneLit->literal->value = "1";
                stepExpr = std::move(oneLit);
            }

            VarDecl iterDecl;
            iterDecl.type = hasVarType ? cloneType(varType.get()) : nullptr;
            if (!iterDecl.type) {
                iterDecl.type = std::make_unique<Type>();
                iterDecl.type->base = std::make_unique<QualifiedName>();
                iterDecl.type->base->parts = {"i32"};
            }
            
            auto limitTypeCopy = cloneType(iterDecl.type.get());

            VarDecl::Item iterItem;
            iterItem.name = iterVar;
            iterItem.init = std::move(startExpr);
            iterDecl.items.push_back(std::move(iterItem));

            auto iterDeclStmt = std::make_unique<Stmt>();
            iterDeclStmt->kind = Stmt::Kind::VarDecl;
            iterDeclStmt->var_decl = std::move(iterDecl);
            desugaredBlock->block.stmts.push_back(std::move(iterDeclStmt));

            VarDecl limitDecl;
            limitDecl.type = std::move(limitTypeCopy);
            VarDecl::Item limitItem;
            limitItem.name = limitVar;
            limitItem.init = std::move(endExpr);
            limitDecl.items.push_back(std::move(limitItem));

            auto limitDeclStmt = std::make_unique<Stmt>();
            limitDeclStmt->kind = Stmt::Kind::VarDecl;
            limitDeclStmt->var_decl = std::move(limitDecl);
            desugaredBlock->block.stmts.push_back(std::move(limitDeclStmt));

            auto whileStmt = std::make_unique<Stmt>();
            whileStmt->kind = Stmt::Kind::While;

            auto condExpr = std::make_unique<Expr>();
            condExpr->kind = Expr::Kind::Binary;
            condExpr->binary.op = BinaryOp::Lt;
            condExpr->binary.lhs = makeIdentExpr(iterVar);
            condExpr->binary.rhs = makeIdentExpr(limitVar);
            whileStmt->while_stmt.cond = std::move(condExpr);

            auto bodyBlock = std::make_unique<Stmt>();
            bodyBlock->kind = Stmt::Kind::Block;

            if (hasVarType) {
                VarDecl varDecl;
                varDecl.type = cloneType(varType.get());
                VarDecl::Item varItem;
                varItem.name = varName;
                varItem.init = makeIdentExpr(iterVar);
                varDecl.items.push_back(std::move(varItem));

                auto varDeclStmt = std::make_unique<Stmt>();
                varDeclStmt->kind = Stmt::Kind::VarDecl;
                varDeclStmt->var_decl = std::move(varDecl);
                bodyBlock->block.stmts.push_back(std::move(varDeclStmt));
            } else {
                auto assignExpr = std::make_unique<Expr>();
                assignExpr->kind = Expr::Kind::Assign;
                assignExpr->assign.op = AssignOp::Assign;
                assignExpr->assign.lhs = makeIdentExpr(varName);
                assignExpr->assign.rhs = makeIdentExpr(iterVar);

                auto assignStmt = std::make_unique<Stmt>();
                assignStmt->kind = Stmt::Kind::ExprStmt;
                assignStmt->expr_stmt = std::move(assignExpr);
                bodyBlock->block.stmts.push_back(std::move(assignStmt));
            }

            if (whereCond) {
                auto ifGuard = std::make_unique<Expr>();
                ifGuard->kind = Expr::Kind::Unary;
                ifGuard->unary.op = UnaryOp::Not;
                ifGuard->unary.expr = cloneExpr(whereCond.get());
                lowerExpr(ifGuard->unary.expr.get());

                auto guardIfStmt = std::make_unique<Stmt>();
                guardIfStmt->kind = Stmt::Kind::If;
                guardIfStmt->if_stmt.cond = std::move(ifGuard);

                auto thenBlock = std::make_unique<Stmt>();
                thenBlock->kind = Stmt::Kind::Block;

                auto incAssignForContinue = std::make_unique<Expr>();
                incAssignForContinue->kind = Expr::Kind::Assign;
                incAssignForContinue->assign.op = AssignOp::Assign;
                incAssignForContinue->assign.lhs = makeIdentExpr(iterVar);

                auto addExprForCont = std::make_unique<Expr>();
                addExprForCont->kind = Expr::Kind::Binary;
                addExprForCont->binary.op = BinaryOp::Add;
                addExprForCont->binary.lhs = makeIdentExpr(iterVar);
                addExprForCont->binary.rhs = cloneExpr(stepExpr.get());
                incAssignForContinue->assign.rhs = std::move(addExprForCont);

                auto incStmtForCont = std::make_unique<Stmt>();
                incStmtForCont->kind = Stmt::Kind::ExprStmt;
                incStmtForCont->expr_stmt = std::move(incAssignForContinue);
                thenBlock->block.stmts.push_back(std::move(incStmtForCont));

                auto continueStmt = std::make_unique<Stmt>();
                continueStmt->kind = Stmt::Kind::Continue;
                thenBlock->block.stmts.push_back(std::move(continueStmt));

                guardIfStmt->if_stmt.then_block = std::move(thenBlock);
                bodyBlock->block.stmts.push_back(std::move(guardIfStmt));
            }

            if (loopBody) {
                if (loopBody->kind == Stmt::Kind::Block) {
                    for (auto& child : loopBody->block.stmts) {
                        bodyBlock->block.stmts.push_back(std::move(child));
                    }
                } else {
                    bodyBlock->block.stmts.push_back(std::move(loopBody));
                }
            }

            auto incAssign = std::make_unique<Expr>();
            incAssign->kind = Expr::Kind::Assign;
            incAssign->assign.op = AssignOp::Assign;
            incAssign->assign.lhs = makeIdentExpr(iterVar);

            auto addExpr = std::make_unique<Expr>();
            addExpr->kind = Expr::Kind::Binary;
            addExpr->binary.op = BinaryOp::Add;
            addExpr->binary.lhs = makeIdentExpr(iterVar);
            addExpr->binary.rhs = std::move(stepExpr);
            incAssign->assign.rhs = std::move(addExpr);

            auto incStmt = std::make_unique<Stmt>();
            incStmt->kind = Stmt::Kind::ExprStmt;
            incStmt->expr_stmt = std::move(incAssign);
            bodyBlock->block.stmts.push_back(std::move(incStmt));

            whileStmt->while_stmt.body = std::move(bodyBlock);
            desugaredBlock->block.stmts.push_back(std::move(whileStmt));

            *stmt = std::move(*desugaredBlock);
            lowerStmt(stmt);
        }
    }

    TypeModifier cloneTypeModifier(const TypeModifier& src) const {
        TypeModifier dst;
        dst.kind = src.kind;
        for (const auto& p : src.func_params) {
            dst.func_params.push_back(cloneType(p.get()));
        }
        dst.func_return = cloneType(src.func_return.get());
        dst.throws_type = cloneType(src.throws_type.get());
        return dst;
    }

    bool isPointerLikeType(const Type* type) const {
        if (!type) return false;
        if (!type->modifiers.empty()) {
            const auto& lastMod = type->modifiers.back();
            if (lastMod.kind == TypeModifier::Kind::Pointer ||
                lastMod.kind == TypeModifier::Kind::Reference) {
                return true;
            }
        }
        if (type->base && !type->base->parts.empty()) {
            const std::string& baseName = type->base->parts.back();
            if (baseName == "ptr") return true;
        }
        return false;
    }

    void collectAndLowerCoalesceInExpr(Expr* expr, std::vector<std::unique_ptr<Stmt>>& prefixStmts) {
        if (!expr) return;

        switch (expr->kind) {
            case Expr::Kind::Unary:
            case Expr::Kind::Move:
                collectAndLowerCoalesceInExpr(expr->unary.expr.get(), prefixStmts);
                break;
            case Expr::Kind::Try:
                collectAndLowerCoalesceInExpr(expr->try_expr.expr.get(), prefixStmts);
                break;
            case Expr::Kind::Group:
                collectAndLowerCoalesceInExpr(expr->group.expr.get(), prefixStmts);
                break;
            case Expr::Kind::Cast:
                collectAndLowerCoalesceInExpr(expr->cast.base.get(), prefixStmts);
                break;
            case Expr::Kind::Assign:
                collectAndLowerCoalesceInExpr(expr->assign.lhs.get(), prefixStmts);
                collectAndLowerCoalesceInExpr(expr->assign.rhs.get(), prefixStmts);
                break;
            case Expr::Kind::Ternary:
                collectAndLowerCoalesceInExpr(expr->ternary.cond.get(), prefixStmts);
                collectAndLowerCoalesceInExpr(expr->ternary.then_expr.get(), prefixStmts);
                collectAndLowerCoalesceInExpr(expr->ternary.else_expr.get(), prefixStmts);
                break;
            case Expr::Kind::Postfix:
                collectAndLowerCoalesceInExpr(expr->postfix.base.get(), prefixStmts);
                for (auto& op : expr->postfix.ops) {
                    for (auto& a : op.args) collectAndLowerCoalesceInExpr(a.get(), prefixStmts);
                    if (op.index) collectAndLowerCoalesceInExpr(op.index.get(), prefixStmts);
                }
                break;
            case Expr::Kind::StructInit:
                for (auto& f : expr->struct_init.fields) collectAndLowerCoalesceInExpr(f.second.get(), prefixStmts);
                break;
            case Expr::Kind::ArrayLiteral:
                for (auto& item : expr->array_items) collectAndLowerCoalesceInExpr(item.get(), prefixStmts);
                break;
            case Expr::Kind::Intrinsic:
                for (auto& a : expr->intrinsic.args) collectAndLowerCoalesceInExpr(a.get(), prefixStmts);
                break;
            case Expr::Kind::Binary: {
                collectAndLowerCoalesceInExpr(expr->binary.lhs.get(), prefixStmts);
                collectAndLowerCoalesceInExpr(expr->binary.rhs.get(), prefixStmts);

                if (expr->binary.op == BinaryOp::Coalesce) {
                    auto lhs = std::move(expr->binary.lhs);
                    auto rhs = std::move(expr->binary.rhs);

                    if (lhs && lhs->kind == Expr::Kind::Literal &&
                        lhs->literal && lhs->literal->kind == Literal::Kind::Null) {
                        if (rhs) {
                            *expr = std::move(*rhs);
                        }
                        return;
                    }

                    std::string varName = nextCoalesceVarName();

                    VarDecl decl;
                    auto ptrType = std::make_unique<Type>();
                    ptrType->base = std::make_unique<QualifiedName>();
                    ptrType->base->parts.push_back("ptr");
                    decl.type = std::move(ptrType);

                    VarDecl::Item item;
                    item.name = varName;
                    item.init = std::move(lhs);
                    decl.items.push_back(std::move(item));

                    auto declStmt = std::make_unique<Stmt>();
                    declStmt->kind = Stmt::Kind::VarDecl;
                    declStmt->var_decl = std::move(decl);
                    prefixStmts.push_back(std::move(declStmt));

                    auto assignExpr = std::make_unique<Expr>();
                    assignExpr->kind = Expr::Kind::Assign;
                    assignExpr->assign.op = AssignOp::Assign;
                    assignExpr->assign.lhs = makeIdentExpr(varName);
                    assignExpr->assign.rhs = std::move(rhs);

                    auto assignStmt = std::make_unique<Stmt>();
                    assignStmt->kind = Stmt::Kind::ExprStmt;
                    assignStmt->expr_stmt = std::move(assignExpr);

                    auto thenBlock = std::make_unique<Stmt>();
                    thenBlock->kind = Stmt::Kind::Block;
                    thenBlock->block.stmts.push_back(std::move(assignStmt));

                    auto condExpr = std::make_unique<Expr>();
                    condExpr->kind = Expr::Kind::Binary;
                    condExpr->binary.op = BinaryOp::Eq;
                    condExpr->binary.lhs = makeIdentExpr(varName);
                    condExpr->binary.rhs = makeNullLiteral();

                    auto ifStmt = std::make_unique<Stmt>();
                    ifStmt->kind = Stmt::Kind::If;
                    ifStmt->if_stmt.cond = std::move(condExpr);
                    ifStmt->if_stmt.then_block = std::move(thenBlock);

                    prefixStmts.push_back(std::move(ifStmt));

                    auto replacement = makeIdentExpr(varName);
                    *expr = std::move(*replacement);
                }
                break;
            }
            default:
                break;
        }
    }

    void lowerStmtList(std::vector<std::unique_ptr<Stmt>>& stmts) {
        std::vector<std::unique_ptr<Stmt>> expanded;
        expanded.reserve(stmts.size());

        for (auto& s : stmts) {
            if (!s) continue;

            if (s->kind == Stmt::Kind::VarDecl) {
                recordVarStructType("", s->var_decl.type.get());
                std::vector<std::unique_ptr<Stmt>> prefix;
                std::vector<std::unique_ptr<Stmt>> suffixCtorCalls;

                for (auto& it : s->var_decl.items) {
                    recordVarStructType(it.name, s->var_decl.type.get());
                    if (it.init) {
                        lowerExpr(it.init.get());
                        collectAndLowerCoalesceInExpr(it.init.get(), prefix);
                        lowerConstructorCallInInit(it.name, it.init.get());

                        std::string ctorStruct;
                        if (isConstructCallExpr(it.init.get(), ctorStruct)) {
                            auto callStmt = std::make_unique<Stmt>();
                            callStmt->kind = Stmt::Kind::ExprStmt;
                            callStmt->expr_stmt = std::move(it.init);
                            suffixCtorCalls.push_back(std::move(callStmt));
                        }
                    }
                    for (auto& a : it.args) {
                        if (a) {
                            lowerExpr(a.get());
                            collectAndLowerCoalesceInExpr(a.get(), prefix);
                        }
                    }
                }

                for (auto& p : prefix) {
                    expanded.push_back(std::move(p));
                }
                expanded.push_back(std::move(s));
                for (auto& cStmt : suffixCtorCalls) {
                    expanded.push_back(std::move(cStmt));
                }
                continue;
            }

            lowerStmt(s.get());
            if (s->kind == Stmt::Kind::Block && !prefixNeedsIsolating(s.get())) {
                for (auto& child : s->block.stmts) {
                    expanded.push_back(std::move(child));
                }
            } else {
                expanded.push_back(std::move(s));
            }
        }

        stmts = std::move(expanded);
    }

    bool prefixNeedsIsolating(Stmt* s) const {
        return s && s->kind == Stmt::Kind::Block && false;
    }

    std::unique_ptr<Expr> cloneExpr(const Expr* src) const {
        if (!src) return nullptr;

        auto dst = std::make_unique<Expr>();
        dst->kind = src->kind;
        dst->file = src->file;
        dst->line_start = src->line_start;
        dst->column_start = src->column_start;
        dst->line_end = src->line_end;
        dst->column_end = src->column_end;
        dst->array_size = src->array_size;

        if (src->literal) {
            dst->literal = std::make_unique<Literal>();
            dst->literal->kind = src->literal->kind;
            dst->literal->value = src->literal->value;
        }

        if (src->ident) {
            dst->ident = std::make_unique<QualifiedName>();
            dst->ident->parts = src->ident->parts;
            dst->ident->is_absolute = src->ident->is_absolute;
        }

        dst->unary.op = src->unary.op;
        dst->unary.expr = cloneExpr(src->unary.expr.get());

        dst->try_expr.expr = cloneExpr(src->try_expr.expr.get());

        dst->binary.op = src->binary.op;
        dst->binary.lhs = cloneExpr(src->binary.lhs.get());
        dst->binary.rhs = cloneExpr(src->binary.rhs.get());

        dst->group.expr = cloneExpr(src->group.expr.get());

        dst->assign.op = src->assign.op;
        dst->assign.lhs = cloneExpr(src->assign.lhs.get());
        dst->assign.rhs = cloneExpr(src->assign.rhs.get());

        dst->ternary.cond = cloneExpr(src->ternary.cond.get());
        dst->ternary.then_expr = cloneExpr(src->ternary.then_expr.get());
        dst->ternary.else_expr = cloneExpr(src->ternary.else_expr.get());

        dst->intrinsic.name = src->intrinsic.name;
        dst->intrinsic.type = cloneType(src->intrinsic.type.get());
        for (const auto& a : src->intrinsic.args) {
            dst->intrinsic.args.push_back(cloneExpr(a.get()));
        }

        dst->postfix.base = cloneExpr(src->postfix.base.get());
        for (const auto& op : src->postfix.ops) {
            Expr::PostfixOp copiedOp;
            copiedOp.kind = op.kind;
            copiedOp.name = op.name;
            copiedOp.index = cloneExpr(op.index.get());
            for (const auto& a : op.args) {
                copiedOp.args.push_back(cloneExpr(a.get()));
            }
            dst->postfix.ops.push_back(std::move(copiedOp));
        }

        dst->cast.base = cloneExpr(src->cast.base.get());
        dst->cast.target = cloneType(src->cast.target.get());

        if (src->new_expr.type) {
            dst->new_expr.type = std::make_unique<QualifiedName>();
            dst->new_expr.type->parts = src->new_expr.type->parts;
            dst->new_expr.type->is_absolute = src->new_expr.type->is_absolute;
        }
        for (const auto& a : src->new_expr.args) {
            dst->new_expr.args.push_back(cloneExpr(a.get()));
        }
        for (const auto& d : src->new_expr.array_dims) {
            dst->new_expr.array_dims.push_back(cloneExpr(d.get()));
        }
        if (src->new_expr.alloc_size) {
            dst->new_expr.alloc_size = std::make_unique<Literal>();
            dst->new_expr.alloc_size->kind = src->new_expr.alloc_size->kind;
            dst->new_expr.alloc_size->value = src->new_expr.alloc_size->value;
        }

        dst->struct_init.type_name = cloneType(src->struct_init.type_name.get());
        for (const auto& f : src->struct_init.fields) {
            dst->struct_init.fields.push_back({f.first, cloneExpr(f.second.get())});
        }

        for (const auto& item : src->array_items) {
            dst->array_items.push_back(cloneExpr(item.get()));
        }

        return dst;
    }

    bool consumeTryAndInjectSlot(Expr* expr, const std::string& slotName) {
        if (!expr) return false;

        if (expr->kind == Expr::Kind::Group && expr->group.expr) {
            return consumeTryAndInjectSlot(expr->group.expr.get(), slotName);
        }

        if (expr->kind == Expr::Kind::Try) {
            if (!expr->try_expr.expr) return false;
            auto inner = std::move(expr->try_expr.expr);
            *expr = std::move(*inner);
            injectErrSlotInExpr(expr, slotName);
            return true;
        }

        switch (expr->kind) {
            case Expr::Kind::Unary:
            case Expr::Kind::Move:
                return consumeTryAndInjectSlot(expr->unary.expr.get(), slotName);
            case Expr::Kind::Binary:
                return consumeTryAndInjectSlot(expr->binary.lhs.get(), slotName) ||
                       consumeTryAndInjectSlot(expr->binary.rhs.get(), slotName);
            case Expr::Kind::Assign:
                return consumeTryAndInjectSlot(expr->assign.lhs.get(), slotName) ||
                       consumeTryAndInjectSlot(expr->assign.rhs.get(), slotName);
            case Expr::Kind::Ternary:
                return consumeTryAndInjectSlot(expr->ternary.cond.get(), slotName) ||
                       consumeTryAndInjectSlot(expr->ternary.then_expr.get(), slotName) ||
                       consumeTryAndInjectSlot(expr->ternary.else_expr.get(), slotName);
            case Expr::Kind::Cast:
                return consumeTryAndInjectSlot(expr->cast.base.get(), slotName);
            default:
                return false;
        }
    }

    void lowerNewExpr(Expr* expr) {
        if (!expr || expr->kind != Expr::Kind::New) return;

        if (expr->new_expr.type && !expr->new_expr.type->parts.empty()) {
            std::string resolved = resolveQualifiedParts(expr->new_expr.type->parts);
            expr->new_expr.type->parts = {resolved};
            expr->new_expr.type->is_absolute = false;
        }

        for (auto& a : expr->new_expr.args) lowerExpr(a.get());
        for (auto& d : expr->new_expr.array_dims) lowerExpr(d.get());

        std::string typeName = (expr->new_expr.type && !expr->new_expr.type->parts.empty())
            ? expr->new_expr.type->parts.back() : "";
        std::string resolvedStruct = resolveKnownStructName(typeName);
        if (!resolvedStruct.empty()) typeName = resolvedStruct;

        bool isArrayAlloc = !expr->new_expr.array_dims.empty();

        if (!isArrayAlloc) {
            auto targetTypeObj = std::make_unique<Type>();
            targetTypeObj->base = std::make_unique<QualifiedName>();
            targetTypeObj->base->parts = {typeName.empty() ? "ptr" : typeName};
            size_t baseSize = sizeofType(targetTypeObj.get());

            auto callAlloc = std::make_unique<Expr>();
            callAlloc->kind = Expr::Kind::Postfix;
            callAlloc->postfix.base = makeIdentExpr("__qalloc", false);

            Expr::PostfixOp callOp;
            callOp.kind = Expr::PostfixOp::Kind::Call;

            auto sizeLit = std::make_unique<Expr>();
            sizeLit->kind = Expr::Kind::Literal;
            sizeLit->literal = std::make_unique<Literal>();
            sizeLit->literal->kind = Literal::Kind::Number;
            sizeLit->literal->value = std::to_string(baseSize);

            callOp.args.push_back(std::move(sizeLit));
            callAlloc->postfix.ops.push_back(std::move(callOp));

            auto castExpr = std::make_unique<Expr>();
            castExpr->kind = Expr::Kind::Cast;
            castExpr->cast.base = std::move(callAlloc);
            
            auto targetType = std::make_unique<Type>();
            targetType->base = std::make_unique<QualifiedName>();
            targetType->base->parts = {typeName.empty() ? "ptr" : typeName};
            TypeModifier pMod;
            pMod.kind = TypeModifier::Kind::Pointer;
            targetType->modifiers.push_back(std::move(pMod));
            castExpr->cast.target = std::move(targetType);

            *expr = std::move(*castExpr);
        } else {
            auto targetTypeObj = std::make_unique<Type>();
            targetTypeObj->base = std::make_unique<QualifiedName>();
            targetTypeObj->base->parts = {typeName.empty() ? "ptr" : typeName};
            size_t baseSize = sizeofType(targetTypeObj.get());

            auto callAllocArray = std::make_unique<Expr>();
            callAllocArray->kind = Expr::Kind::Postfix;
            callAllocArray->postfix.base = makeIdentExpr("__qalloc_array", false);

            Expr::PostfixOp callOp;
            callOp.kind = Expr::PostfixOp::Kind::Call;
            callOp.args.push_back(cloneExpr(expr->new_expr.array_dims[0].get()));

            auto sizeLit = std::make_unique<Expr>();
            sizeLit->kind = Expr::Kind::Literal;
            sizeLit->literal = std::make_unique<Literal>();
            sizeLit->literal->kind = Literal::Kind::Number;
            sizeLit->literal->value = std::to_string(baseSize);
            callOp.args.push_back(std::move(sizeLit));

            callAllocArray->postfix.ops.push_back(std::move(callOp));

            auto castExpr = std::make_unique<Expr>();
            castExpr->kind = Expr::Kind::Cast;
            castExpr->cast.base = std::move(callAllocArray);
            
            auto targetType = std::make_unique<Type>();
            targetType->base = std::make_unique<QualifiedName>();
            targetType->base->parts = {typeName.empty() ? "ptr" : typeName};
            
            TypeModifier pMod1;
            pMod1.kind = TypeModifier::Kind::Pointer;
            targetType->modifiers.push_back(std::move(pMod1));

            TypeModifier pMod2;
            pMod2.kind = TypeModifier::Kind::Pointer;
            targetType->modifiers.push_back(std::move(pMod2));
            
            castExpr->cast.target = std::move(targetType);

            *expr = std::move(*castExpr);
        }
    }

    void lowerDropStmt(Stmt* stmt) {
        if (!stmt || stmt->kind != Stmt::Kind::Drop) return;

        std::string targetVarName = "";
        if (stmt->drop_stmt.expr && stmt->drop_stmt.expr->kind == Expr::Kind::Ident &&
            stmt->drop_stmt.expr->ident && !stmt->drop_stmt.expr->ident->parts.empty()) {
            targetVarName = stmt->drop_stmt.expr->ident->parts.back();
        }

        auto targetExpr1 = cloneExpr(stmt->drop_stmt.expr.get());
        auto targetExpr2 = cloneExpr(stmt->drop_stmt.expr.get());

        lowerExpr(stmt->drop_stmt.expr.get());

        auto blockStmt = std::make_unique<Stmt>();
        blockStmt->kind = Stmt::Kind::Block;

        std::string stType = inferExprStructType(stmt->drop_stmt.expr.get());
        if (!stType.empty() && struct_has_dtor_.count(stType) && !targetVarName.empty()) {
            auto dtorCall = makeDestructCallStmt(targetVarName, stType);
            blockStmt->block.stmts.push_back(std::move(dtorCall));
            *stmt = std::move(*blockStmt);
            return;
        }

        auto freeCall = std::make_unique<Expr>();
        freeCall->kind = Expr::Kind::Postfix;
        freeCall->postfix.base = makeIdentExpr("__qfree", false);

        Expr::PostfixOp freeCallOp;
        freeCallOp.kind = Expr::PostfixOp::Kind::Call;
        freeCallOp.args.push_back(std::move(stmt->drop_stmt.expr));
        freeCall->postfix.ops.push_back(std::move(freeCallOp));

        auto freeStmt = std::make_unique<Stmt>();
        freeStmt->kind = Stmt::Kind::ExprStmt;
        freeStmt->expr_stmt = std::move(freeCall);
        blockStmt->block.stmts.push_back(std::move(freeStmt));

        auto wipeCall = std::make_unique<Expr>();
        wipeCall->kind = Expr::Kind::Postfix;
        wipeCall->postfix.base = makeIdentExpr("__qwipe", false);

        Expr::PostfixOp wipeCallOp;
        wipeCallOp.kind = Expr::PostfixOp::Kind::Call;
        wipeCallOp.args.push_back(std::move(targetExpr1));

        auto sizeLit = std::make_unique<Expr>();
        sizeLit->kind = Expr::Kind::Literal;
        sizeLit->literal = std::make_unique<Literal>();
        sizeLit->literal->kind = Literal::Kind::Number;
        sizeLit->literal->value = "8";
        wipeCallOp.args.push_back(std::move(sizeLit));

        wipeCall->postfix.ops.push_back(std::move(wipeCallOp));

        auto wipeStmt = std::make_unique<Stmt>();
        wipeStmt->kind = Stmt::Kind::ExprStmt;
        wipeStmt->expr_stmt = std::move(wipeCall);
        blockStmt->block.stmts.push_back(std::move(wipeStmt));

        auto assignExpr = std::make_unique<Expr>();
        assignExpr->kind = Expr::Kind::Assign;
        assignExpr->assign.op = AssignOp::Assign;
        assignExpr->assign.lhs = std::move(targetExpr2);
        assignExpr->assign.rhs = makeNullLiteral();

        auto assignStmt = std::make_unique<Stmt>();
        assignStmt->kind = Stmt::Kind::ExprStmt;
        assignStmt->expr_stmt = std::move(assignExpr);
        blockStmt->block.stmts.push_back(std::move(assignStmt));

        *stmt = std::move(*blockStmt);
    }

    void lowerWipeStmt(Stmt* stmt) {
        if (!stmt || stmt->kind != Stmt::Kind::Wipe) return;

        lowerExpr(stmt->wipe_stmt.expr.get());

        auto wipeCall = std::make_unique<Expr>();
        wipeCall->kind = Expr::Kind::Postfix;
        wipeCall->postfix.base = makeIdentExpr("__qwipe", false);

        Expr::PostfixOp callOp;
        callOp.kind = Expr::PostfixOp::Kind::Call;
        callOp.args.push_back(std::move(stmt->wipe_stmt.expr));

        auto sizeLit = std::make_unique<Expr>();
        sizeLit->kind = Expr::Kind::Literal;
        sizeLit->literal = std::make_unique<Literal>();
        sizeLit->literal->kind = Literal::Kind::Number;
        sizeLit->literal->value = "8"; 
        callOp.args.push_back(std::move(sizeLit));

        wipeCall->postfix.ops.push_back(std::move(callOp));

        stmt->kind = Stmt::Kind::ExprStmt;
        stmt->expr_stmt = std::move(wipeCall);
    }

    bool tryHandleStmtInDo(Stmt* s, const std::string& slotName) {
        if (!s) return false;
        if (s->kind == Stmt::Kind::ExprStmt) {
            return consumeTryAndInjectSlot(s->expr_stmt.get(), slotName);
        }
        if (s->kind == Stmt::Kind::VarDecl) {
            bool found = false;
            for (auto& it : s->var_decl.items) {
                if (consumeTryAndInjectSlot(it.init.get(), slotName)) found = true;
                for (auto& a : it.args) {
                    if (consumeTryAndInjectSlot(a.get(), slotName)) found = true;
                }
            }
            return found;
        }
        if (s->kind == Stmt::Kind::Return) {
            return consumeTryAndInjectSlot(s->return_values.get(), slotName);
        }
        return false;
    }

    void injectErrSlotInExpr(Expr* expr, const std::string& slotName) {
        if (!expr) return;

        switch (expr->kind) {
            case Expr::Kind::Postfix: {
                injectErrSlotInExpr(expr->postfix.base.get(), slotName);

                for (size_t i = 0; i < expr->postfix.ops.size(); ++i) {
                    auto& op = expr->postfix.ops[i];
                    for (auto& arg : op.args) {
                        injectErrSlotInExpr(arg.get(), slotName);
                    }
                    if (op.index) {
                        injectErrSlotInExpr(op.index.get(), slotName);
                    }
                    if (op.kind == Expr::PostfixOp::Kind::Call) {
                        bool isThrowingCall = false;
                        if (i == 0 &&
                            expr->postfix.base &&
                            expr->postfix.base->kind == Expr::Kind::Ident &&
                            expr->postfix.base->ident &&
                            !expr->postfix.base->ident->parts.empty()) {
                            isThrowingCall = throwing_functions.count(expr->postfix.base->ident->parts.back()) > 0;
                        } else if (i > 0) {
                            const auto& prev = expr->postfix.ops[i - 1];
                            if (!prev.name.empty()) {
                                isThrowingCall = throwing_functions.count(prev.name) > 0;
                            }
                        }
                        if (isThrowingCall) {
                            op.args.push_back(makeRefExpr(slotName));
                        }
                    }
                }
                break;
            }
            case Expr::Kind::Group:
                injectErrSlotInExpr(expr->group.expr.get(), slotName);
                break;
            case Expr::Kind::Unary:
            case Expr::Kind::Move:
                injectErrSlotInExpr(expr->unary.expr.get(), slotName);
                break;
            case Expr::Kind::Binary:
                injectErrSlotInExpr(expr->binary.lhs.get(), slotName);
                injectErrSlotInExpr(expr->binary.rhs.get(), slotName);
                break;
            case Expr::Kind::Assign:
                injectErrSlotInExpr(expr->assign.lhs.get(), slotName);
                injectErrSlotInExpr(expr->assign.rhs.get(), slotName);
                break;
            case Expr::Kind::Ternary:
                injectErrSlotInExpr(expr->ternary.cond.get(), slotName);
                injectErrSlotInExpr(expr->ternary.then_expr.get(), slotName);
                injectErrSlotInExpr(expr->ternary.else_expr.get(), slotName);
                break;
            case Expr::Kind::Cast:
                injectErrSlotInExpr(expr->cast.base.get(), slotName);
                break;
            default:
                break;
        }
    }

    std::unique_ptr<Type> cloneType(const Type* src) const {
        if (!src) return nullptr;
        auto dst = std::make_unique<Type>();
        dst->file = src->file;
        dst->line_start = src->line_start;
        dst->column_start = src->column_start;
        dst->is_array = src->is_array;
        dst->unsized_array = src->unsized_array;
        dst->qualifiers = src->qualifiers;
        dst->bit_width = src->bit_width ? std::make_unique<Literal>(*src->bit_width) : nullptr;
        for (const auto& dim : src->array_dims) {
            if (dim) dst->array_dims.push_back(std::make_unique<Literal>(*dim));
        }

        for (const auto& mod : src->modifiers) {
            dst->modifiers.push_back(cloneTypeModifier(mod));
        }

        if (src->base) {
            auto newBase = std::make_unique<QualifiedName>();
            newBase->parts = src->base->parts;
            newBase->is_absolute = src->base->is_absolute;
            dst->base = std::move(newBase);
        }
        return dst;
    }

    std::unique_ptr<Expr> makeIdentExpr(const std::string& name, bool isAbs = false) const {
        auto expr = std::make_unique<Expr>();
        expr->kind = Expr::Kind::Ident;
        expr->ident = std::make_unique<QualifiedName>();
        expr->ident->parts.push_back(name);
        expr->ident->is_absolute = isAbs;
        return expr;
    }

    std::unique_ptr<Expr> makeRefExpr(const std::string& name) const {
        auto refExpr = std::make_unique<Expr>();
        refExpr->kind = Expr::Kind::Unary;
        refExpr->unary.op = UnaryOp::Ref;
        refExpr->unary.expr = makeIdentExpr(name, false);
        return refExpr;
    }

    std::unique_ptr<Expr> makeNullLiteral() const {
        auto nullLit = std::make_unique<Expr>();
        nullLit->kind = Expr::Kind::Literal;
        nullLit->literal = std::make_unique<Literal>();
        nullLit->literal->kind = Literal::Kind::Null;
        nullLit->literal->value = "null";
        return nullLit;
    }

    bool isConstructCallExpr(const Expr* expr, std::string& outStructName) const {
        if (!expr || expr->kind != Expr::Kind::Postfix) return false;
        if (!expr->postfix.base ||
            expr->postfix.base->kind != Expr::Kind::Ident ||
            !expr->postfix.base->ident ||
            expr->postfix.base->ident->parts.empty()) return false;

        const std::string& fnName = expr->postfix.base->ident->parts.back();
        if (fnName.size() > 10 &&
            fnName.rfind("_construct") == fnName.size() - 10 &&
            !expr->postfix.ops.empty() &&
            expr->postfix.ops[0].kind == Expr::PostfixOp::Kind::Call) {
            outStructName = fnName.substr(0, fnName.size() - 10);
            return true;
        }
        return false;
    }

    void lowerConstructorCallInInit(const std::string& targetVarName, Expr* initExpr) {
        std::string structName;
        if (!isConstructCallExpr(initExpr, structName)) return;
        auto& callOp = initExpr->postfix.ops[0];
        bool hasThisArg = !callOp.args.empty() &&
                          callOp.args[0] &&
                          callOp.args[0]->kind == Expr::Kind::Unary &&
                          callOp.args[0]->unary.op == UnaryOp::Ref &&
                          callOp.args[0]->unary.expr &&
                          callOp.args[0]->unary.expr->kind == Expr::Kind::Ident &&
                          callOp.args[0]->unary.expr->ident &&
                          !callOp.args[0]->unary.expr->ident->parts.empty() &&
                          callOp.args[0]->unary.expr->ident->parts.back() == targetVarName;
        if (!hasThisArg) {
            callOp.args.insert(callOp.args.begin(), makeRefExpr(targetVarName));
        }
    }

    bool isInterfaceTypeName(const std::string& typeName, std::string& outIface) const {
        std::string resolved = resolveQualifiedParts({typeName});
        if (interfaces_.count(resolved)) {
            outIface = resolved;
            return true;
        }
        return false;
    }

    void collectStructFields(StructDef* st, const std::string& mangledStructName) {
        if (!st) return;
        auto& fieldList = struct_fields_[mangledStructName];
        fieldList.clear();

        std::unordered_set<std::string> existingMemberNames;
        for (const auto& mem : st->members) {
            if (auto vd = dynamic_cast<VarDecl*>(mem.get())) {
                for (const auto& it : vd->items) {
                    existingMemberNames.insert(it.name);
                }
            }
        }

        std::vector<std::unique_ptr<Node>> composedMembers;

        if (st->base && !st->base->parts.empty()) {
            std::string ifaceName = resolveQualifiedParts(st->base->parts);
            auto it = interfaces_.find(ifaceName);
            if (it != interfaces_.end()) {
                struct_parent_iface_[mangledStructName] = ifaceName;
                for (const auto& f : it->second.fields) {
                    std::string fType = (f.type && f.type->base && !f.type->base->parts.empty())
                        ? resolveQualifiedParts(f.type->base->parts) : "";
                    bool isPtr = isPointerLikeType(f.type.get());
                    size_t arrCnt = arrayElemCount(f.type.get());
                    fieldList.push_back({f.name, fType, isPtr, arrCnt});

                    if (!existingMemberNames.count(f.name)) {
                        VarDecl injectedField;
                        injectedField.visibility = Visibility::Public;
                        injectedField.type = cloneType(f.type.get());
                        VarDecl::Item item;
                        item.name = f.name;
                        injectedField.items.push_back(std::move(item));
                        composedMembers.push_back(std::make_unique<VarDecl>(std::move(injectedField)));
                        existingMemberNames.insert(f.name);
                    }
                }
            }
        }

        for (auto& mem : st->members) {
            if (auto vd = dynamic_cast<VarDecl*>(mem.get())) {
                std::string fType = (vd->type && vd->type->base && !vd->type->base->parts.empty())
                    ? resolveQualifiedParts(vd->type->base->parts) : "";
                bool isPtr = isPointerLikeType(vd->type.get());
                size_t arrCnt = arrayElemCount(vd->type.get());
                for (const auto& it : vd->items) {
                    fieldList.push_back({it.name, fType, isPtr, arrCnt});
                }
            }
            composedMembers.push_back(std::move(mem));
        }
        st->members = std::move(composedMembers);
    }


    /*bool tryLowerInterfaceAssign(Expr* assignExpr, std::vector<std::unique_ptr<Stmt>>& outStmts) {
        if (!assignExpr || assignExpr->kind != Expr::Kind::Assign || assignExpr->assign.op != AssignOp::Assign) {
            return false;
        }
        if (!assignExpr->assign.lhs || assignExpr->assign.lhs->kind != Expr::Kind::Ident ||
            !assignExpr->assign.lhs->ident || assignExpr->assign.lhs->ident->parts.empty()) {
            return false;
        }

        const std::string& varName = assignExpr->assign.lhs->ident->parts.back();
        auto it = var_interface_types_.find(varName);
        if (it == var_interface_types_.end()) return false;

        const std::string& ifaceName = it->second;
        std::string rhsStruct = inferExprStructType(assignExpr->assign.rhs.get());
        if (rhsStruct.empty()) return false;

        std::string resolvedStruct = resolveKnownStructName(rhsStruct);
        if (!resolvedStruct.empty()) rhsStruct = resolvedStruct;

        auto setData = std::make_unique<Expr>();
        setData->kind = Expr::Kind::Assign;
        setData->assign.op = AssignOp::Assign;

        auto lhsData = std::make_unique<Expr>();
        lhsData->kind = Expr::Kind::Postfix;
        lhsData->postfix.base = makeIdentExpr(varName, false);
        Expr::PostfixOp dataOp;
        dataOp.kind = Expr::PostfixOp::Kind::MemberAccess;
        dataOp.name = "data";
        lhsData->postfix.ops.push_back(std::move(dataOp));

        setData->assign.lhs = std::move(lhsData);
        setData->assign.rhs = cloneExpr(assignExpr->assign.rhs.get());

        auto stData = std::make_unique<Stmt>();
        stData->kind = Stmt::Kind::ExprStmt;
        stData->expr_stmt = std::move(setData);
        outStmts.push_back(std::move(stData));

        auto setVtable = std::make_unique<Expr>();
        setVtable->kind = Expr::Kind::Assign;
        setVtable->assign.op = AssignOp::Assign;

        auto lhsVt = std::make_unique<Expr>();
        lhsVt->kind = Expr::Kind::Postfix;
        lhsVt->postfix.base = makeIdentExpr(varName, false);
        Expr::PostfixOp vtOp;
        vtOp.kind = Expr::PostfixOp::Kind::MemberAccess;
        vtOp.name = "vtable";
        lhsVt->postfix.ops.push_back(std::move(vtOp));

        auto vtRef = std::make_unique<Expr>();
        vtRef->kind = Expr::Kind::Unary;
        vtRef->unary.op = UnaryOp::Ref;
        vtRef->unary.expr = makeIdentExpr(rhsStruct + "_" + ifaceName + "_vtable", true);

        setVtable->assign.lhs = std::move(lhsVt);
        setVtable->assign.rhs = std::move(vtRef);

        auto stVt = std::make_unique<Stmt>();
        stVt->kind = Stmt::Kind::ExprStmt;
        stVt->expr_stmt = std::move(setVtable);
        outStmts.push_back(std::move(stVt));

        return true;
    }*/

    bool tryLowerInterfaceAssign(Expr* assignExpr, std::vector<std::unique_ptr<Stmt>>& outStmts) {
        if (!assignExpr || assignExpr->kind != Expr::Kind::Assign || assignExpr->assign.op != AssignOp::Assign) {
            return false;
        }
        if (!assignExpr->assign.lhs) return false;

        bool lhsIsPtrToFatPtr = false;
        std::string ifaceName = resolveInterfaceFromExpr(assignExpr->assign.lhs.get(), lhsIsPtrToFatPtr);
        if (ifaceName.empty()) return false;

        std::string rhsStruct = inferExprStructType(assignExpr->assign.rhs.get());
        if (rhsStruct.empty()) return false;

        std::string resolvedStruct = resolveKnownStructName(rhsStruct);
        if (!resolvedStruct.empty()) rhsStruct = resolvedStruct;

        // Jika RHS bukan pointer (misal lvalue struct `d`), ambil alamatnya (&d).
        // Jika RHS sudah pointer (misal `ptrD` atau `new Derived`), gunakan langsung.
        std::unique_ptr<Expr> dataRhs = cloneExpr(assignExpr->assign.rhs.get());
        if (!isExprAlreadyPointer(dataRhs.get())) {
            auto refExpr = std::make_unique<Expr>();
            refExpr->kind = Expr::Kind::Unary;
            refExpr->unary.op = UnaryOp::Ref;
            refExpr->unary.expr = std::move(dataRhs);
            dataRhs = std::move(refExpr);
        }

        std::unique_ptr<Expr> baseTarget = buildFatPtrValueExpr(
            cloneExpr(assignExpr->assign.lhs.get()),
            lhsIsPtrToFatPtr
        );

        // 1. target.data = <dataRhs>
        auto setData = std::make_unique<Expr>();
        setData->kind = Expr::Kind::Assign;
        setData->assign.op = AssignOp::Assign;

        auto lhsData = std::make_unique<Expr>();
        lhsData->kind = Expr::Kind::Postfix;
        lhsData->postfix.base = cloneExpr(baseTarget.get());
        Expr::PostfixOp dataOp;
        dataOp.kind = Expr::PostfixOp::Kind::MemberAccess;
        dataOp.name = "data";
        lhsData->postfix.ops.push_back(std::move(dataOp));

        setData->assign.lhs = std::move(lhsData);
        setData->assign.rhs = std::move(dataRhs);

        auto stData = std::make_unique<Stmt>();
        stData->kind = Stmt::Kind::ExprStmt;
        stData->expr_stmt = std::move(setData);
        outStmts.push_back(std::move(stData));

        // 2. target.vtable = &<Derived>_<Iface>_vtable
        auto setVtable = std::make_unique<Expr>();
        setVtable->kind = Expr::Kind::Assign;
        setVtable->assign.op = AssignOp::Assign;

        auto lhsVt = std::make_unique<Expr>();
        lhsVt->kind = Expr::Kind::Postfix;
        lhsVt->postfix.base = std::move(baseTarget);
        Expr::PostfixOp vtOp;
        vtOp.kind = Expr::PostfixOp::Kind::MemberAccess;
        vtOp.name = "vtable";
        lhsVt->postfix.ops.push_back(std::move(vtOp));

        auto vtRef = std::make_unique<Expr>();
        vtRef->kind = Expr::Kind::Unary;
        vtRef->unary.op = UnaryOp::Ref;
        vtRef->unary.expr = makeIdentExpr(rhsStruct + "_" + ifaceName + "_vtable", true);

        setVtable->assign.lhs = std::move(lhsVt);
        setVtable->assign.rhs = std::move(vtRef);

        auto stVt = std::make_unique<Stmt>();
        stVt->kind = Stmt::Kind::ExprStmt;
        stVt->expr_stmt = std::move(setVtable);
        outStmts.push_back(std::move(stVt));

        return true;
    }



    /*bool tryLowerInterfaceMethodCall(Expr* postfixExpr) {
        if (!postfixExpr || postfixExpr->kind != Expr::Kind::Postfix) return false;
        if (!postfixExpr->postfix.base || postfixExpr->postfix.base->kind != Expr::Kind::Ident ||
            !postfixExpr->postfix.base->ident || postfixExpr->postfix.base->ident->parts.empty()) {
            return false;
        }
        if (postfixExpr->postfix.ops.size() < 2) return false;

        const std::string& varName = postfixExpr->postfix.base->ident->parts.back();
        auto it = var_interface_types_.find(varName);
        if (it == var_interface_types_.end()) return false;

        const std::string& ifaceName = it->second;
        const auto& memOp = postfixExpr->postfix.ops[0];
        auto& callOp = postfixExpr->postfix.ops[1];

        if (memOp.kind != Expr::PostfixOp::Kind::MemberAccess || callOp.kind != Expr::PostfixOp::Kind::Call) {
            return false;
        }

        auto dataAccess = std::make_unique<Expr>();
        dataAccess->kind = Expr::Kind::Postfix;
        dataAccess->postfix.base = makeIdentExpr(varName, false);
        Expr::PostfixOp dataOp;
        dataOp.kind = Expr::PostfixOp::Kind::MemberAccess;
        dataOp.name = "data";
        dataAccess->postfix.ops.push_back(std::move(dataOp));

        std::vector<std::unique_ptr<Expr>> newArgs;
        newArgs.push_back(std::move(dataAccess));
        for (auto& a : callOp.args) {
            newArgs.push_back(std::move(a));
        }

        auto vtAccess = std::make_unique<Expr>();
        vtAccess->kind = Expr::Kind::Postfix;
        vtAccess->postfix.base = makeIdentExpr(varName, false);
        Expr::PostfixOp vtOp;
        vtOp.kind = Expr::PostfixOp::Kind::MemberAccess;
        vtOp.name = "vtable";
        vtAccess->postfix.ops.push_back(std::move(vtOp));

        auto vtCast = std::make_unique<Expr>();
        vtCast->kind = Expr::Kind::Cast;
        vtCast->cast.base = std::move(vtAccess);

        auto vtPtrType = makeNamedValueType(ifaceName + "_VTable");
        TypeModifier pMod;
        pMod.kind = TypeModifier::Kind::Pointer;
        vtPtrType->modifiers.push_back(std::move(pMod));
        vtCast->cast.target = std::move(vtPtrType);

        // Dereference ((Base_VTable*)obj.vtable) -> get (*((Base_VTable*)obj.vtable)).get_id
        auto vtDeref = std::make_unique<Expr>();
        vtDeref->kind = Expr::Kind::Unary;
        vtDeref->unary.op = UnaryOp::Deref;
        vtDeref->unary.expr = std::move(vtCast);

        auto fnPtrAccess = std::make_unique<Expr>();
        fnPtrAccess->kind = Expr::Kind::Postfix;
        fnPtrAccess->postfix.base = std::move(vtDeref);
        Expr::PostfixOp memberOp;
        memberOp.kind = Expr::PostfixOp::Kind::MemberAccess;
        memberOp.name = memOp.name;
        fnPtrAccess->postfix.ops.push_back(std::move(memberOp));
        lowerArrowInPostfix(fnPtrAccess.get());

        auto newCall = std::make_unique<Expr>();
        newCall->kind = Expr::Kind::Postfix;
        newCall->postfix.base = std::move(fnPtrAccess);

        Expr::PostfixOp finalCallOp;
        finalCallOp.kind = Expr::PostfixOp::Kind::Call;
        finalCallOp.args = std::move(newArgs);
        newCall->postfix.ops.push_back(std::move(finalCallOp));

        if (postfixExpr->postfix.ops.size() == 2) {
            *postfixExpr = std::move(*newCall);
        } else {
            postfixExpr->postfix.base = std::move(newCall);
            postfixExpr->postfix.ops.erase(postfixExpr->postfix.ops.begin(), postfixExpr->postfix.ops.begin() + 2);
        }

        return true;
    }*/

    bool tryLowerInterfaceMethodCall(Expr* postfixExpr) {
        if (!postfixExpr || postfixExpr->kind != Expr::Kind::Postfix || !postfixExpr->postfix.base) {
            return false;
        }

        // Cari pasangan MemberAccess diikuti Call pada ops
        size_t memIdx = std::string::npos;
        size_t callIdx = std::string::npos;
        for (size_t i = 0; i + 1 < postfixExpr->postfix.ops.size(); ++i) {
            const auto& opA = postfixExpr->postfix.ops[i];
            const auto& opB = postfixExpr->postfix.ops[i + 1];
            bool isMem = (opA.kind == Expr::PostfixOp::Kind::MemberAccess ||
                          opA.kind == Expr::PostfixOp::Kind::Arrow ||
                          opA.kind == Expr::PostfixOp::Kind::SafeArrow);
            if (isMem && opB.kind == Expr::PostfixOp::Kind::Call) {
                memIdx = i;
                callIdx = i + 1;
                break;
            }
        }

        if (memIdx == std::string::npos || callIdx == std::string::npos) {
            return false;
        }

        // Bangun ekspresi penerima sebelum memIdx (misal `b`, `b[0]`, atau `*pb` / `*pb[0]`)
        std::unique_ptr<Expr> receiverExpr;
        if (memIdx == 0) {
            receiverExpr = cloneExpr(postfixExpr->postfix.base.get());
        } else {
            auto sub = std::make_unique<Expr>();
            sub->kind = Expr::Kind::Postfix;
            sub->postfix.base = cloneExpr(postfixExpr->postfix.base.get());
            for (size_t k = 0; k < memIdx; ++k) {
                Expr::PostfixOp copied;
                copied.kind = postfixExpr->postfix.ops[k].kind;
                copied.name = postfixExpr->postfix.ops[k].name;
                copied.index = cloneExpr(postfixExpr->postfix.ops[k].index.get());
                for (auto& a : postfixExpr->postfix.ops[k].args) {
                    copied.args.push_back(cloneExpr(a.get()));
                }
                sub->postfix.ops.push_back(std::move(copied));
            }
            receiverExpr = std::move(sub);
        }

        bool isPtrToFatPtr = false;
        std::string ifaceName = resolveInterfaceFromExpr(receiverExpr.get(), isPtrToFatPtr);
        if (ifaceName.empty()) return false;

        std::unique_ptr<Expr> fatPtrVal = buildFatPtrValueExpr(std::move(receiverExpr), isPtrToFatPtr);
        const auto& memOp = postfixExpr->postfix.ops[memIdx];
        auto& callOp = postfixExpr->postfix.ops[callIdx];

        // Argumen pertama = fatPtrVal.data
        auto dataAccess = std::make_unique<Expr>();
        dataAccess->kind = Expr::Kind::Postfix;
        dataAccess->postfix.base = cloneExpr(fatPtrVal.get());
        Expr::PostfixOp dataOp;
        dataOp.kind = Expr::PostfixOp::Kind::MemberAccess;
        dataOp.name = "data";
        dataAccess->postfix.ops.push_back(std::move(dataOp));

        std::vector<std::unique_ptr<Expr>> newArgs;
        newArgs.push_back(std::move(dataAccess));
        for (auto& a : callOp.args) {
            newArgs.push_back(std::move(a));
        }

        // VTable lookup: (*((Iface_VTable*)fatPtrVal.vtable)).<method>
        auto vtAccess = std::make_unique<Expr>();
        vtAccess->kind = Expr::Kind::Postfix;
        vtAccess->postfix.base = std::move(fatPtrVal);
        Expr::PostfixOp vtOp;
        vtOp.kind = Expr::PostfixOp::Kind::MemberAccess;
        vtOp.name = "vtable";
        vtAccess->postfix.ops.push_back(std::move(vtOp));

        auto vtCast = std::make_unique<Expr>();
        vtCast->kind = Expr::Kind::Cast;
        vtCast->cast.base = std::move(vtAccess);

        auto vtPtrType = makeNamedValueType(ifaceName + "_VTable");
        TypeModifier pMod;
        pMod.kind = TypeModifier::Kind::Pointer;
        vtPtrType->modifiers.push_back(std::move(pMod));
        vtCast->cast.target = std::move(vtPtrType);

        auto vtDeref = std::make_unique<Expr>();
        vtDeref->kind = Expr::Kind::Unary;
        vtDeref->unary.op = UnaryOp::Deref;
        vtDeref->unary.expr = std::move(vtCast);

        auto fnPtrAccess = std::make_unique<Expr>();
        fnPtrAccess->kind = Expr::Kind::Postfix;
        fnPtrAccess->postfix.base = std::move(vtDeref);
        Expr::PostfixOp memberOp;
        memberOp.kind = Expr::PostfixOp::Kind::MemberAccess;
        memberOp.name = memOp.name;
        fnPtrAccess->postfix.ops.push_back(std::move(memberOp));

        auto newCall = std::make_unique<Expr>();
        newCall->kind = Expr::Kind::Postfix;
        newCall->postfix.base = std::move(fnPtrAccess);

        Expr::PostfixOp finalCallOp;
        finalCallOp.kind = Expr::PostfixOp::Kind::Call;
        finalCallOp.args = std::move(newArgs);
        newCall->postfix.ops.push_back(std::move(finalCallOp));

        if (callIdx + 1 == postfixExpr->postfix.ops.size()) {
            *postfixExpr = std::move(*newCall);
        } else {
            postfixExpr->postfix.base = std::move(newCall);
            postfixExpr->postfix.ops.erase(
                postfixExpr->postfix.ops.begin(),
                postfixExpr->postfix.ops.begin() + static_cast<long>(callIdx + 1)
            );
        }

        return true;
    }


    std::unique_ptr<Type> makePtrType() const {
        auto t = std::make_unique<Type>();
        t->base = std::make_unique<QualifiedName>();
        t->base->parts = {"ptr"};
        return t;
    }

    std::unique_ptr<Type> makeNamedValueType(const std::string& typeName) const {
        auto t = std::make_unique<Type>();
        t->base = std::make_unique<QualifiedName>();
        t->base->parts = {typeName};
        return t;
    }

    void emitInterfaceSupportDecls(const InterfaceMeta& meta, std::vector<std::unique_ptr<Node>>& outDecls) {
        if (!emitted_iface_support_.insert(meta.name).second) return;

        auto fatSt = std::make_unique<StructDef>();
        fatSt->visibility = Visibility::Public;
        fatSt->name = std::make_unique<QualifiedName>();
        fatSt->name->parts = {meta.name + "__FatPtr"};

        auto addFieldToStruct = [&](StructDef* target, const std::string& fieldName, std::unique_ptr<Type> fType) {
            VarDecl vd;
            vd.visibility = Visibility::Public;
            vd.type = std::move(fType);
            VarDecl::Item item;
            item.name = fieldName;
            vd.items.push_back(std::move(item));
            target->members.push_back(std::make_unique<VarDecl>(std::move(vd)));
        };

        addFieldToStruct(fatSt.get(), "data", makePtrType());
        addFieldToStruct(fatSt.get(), "vtable", makePtrType());
        struct_fields_[meta.name + "__FatPtr"] = {
            {"data", "ptr", true, 1},
            {"vtable", "ptr", true, 1}
        };
        outDecls.push_back(std::move(fatSt));

        auto vtSt = std::make_unique<StructDef>();
        vtSt->visibility = Visibility::Public;
        vtSt->name = std::make_unique<QualifiedName>();
        vtSt->name->parts = {meta.name + "_VTable"};

        std::vector<StructFieldMeta> vtFieldMeta;
        for (const auto& m : meta.methods) {
            addFieldToStruct(vtSt.get(), m.name, makePtrType());
            vtFieldMeta.push_back({m.name, "ptr", true, 1});
        }
        struct_fields_[meta.name + "_VTable"] = std::move(vtFieldMeta);
        outDecls.push_back(std::move(vtSt));
    }

    void emitStructVtableInstance(
        const std::string& mangledStructName,
        const std::string& ifaceName,
        std::vector<std::unique_ptr<Node>>& outDecls
    ) {
        auto it = interfaces_.find(ifaceName);
        if (it == interfaces_.end()) return;

        emitInterfaceSupportDecls(it->second, outDecls);

        auto initExpr = std::make_unique<Expr>();
        initExpr->kind = Expr::Kind::StructInit;
        initExpr->struct_init.type_name = makeNamedValueType(ifaceName + "_VTable");

        for (const auto& m : it->second.methods) {
            auto fnAddr = std::make_unique<Expr>();
            fnAddr->kind = Expr::Kind::Unary;
            fnAddr->unary.op = UnaryOp::Ref;
            fnAddr->unary.expr = makeIdentExpr(mangledStructName + "_" + m.name, false);

            initExpr->struct_init.fields.push_back({m.name, std::move(fnAddr)});
        }

        VarDecl vtVar;
        vtVar.visibility = Visibility::Public;
        vtVar.type = makeNamedValueType(ifaceName + "_VTable");

        VarDecl::Item item;
        item.name = mangledStructName + "_" + ifaceName + "_vtable";
        item.init = std::move(initExpr);
        vtVar.items.push_back(std::move(item));

        outDecls.push_back(std::make_unique<VarDecl>(std::move(vtVar)));
    }

    void collectNamespaceSymbols(NamespaceDecl* ns, const std::string& fullPrefix) {
        if (!ns) return;
        std::string nsName = (ns->name && !ns->name->parts.empty()) ? ns->name->parts.back() : "anon";
        std::string thisPrefix = fullPrefix.empty() ? nsName : (fullPrefix + "_" + nsName);
        auto& symSet = ns_all_symbols_[thisPrefix];

        for (auto& item : ns->items) {
            if (auto fn = dynamic_cast<Function*>(item.get())) {
                if (fn->name && !fn->name->parts.empty()) {
                    symSet.insert(fn->name->parts.back());
                    if (fn->is_throws) {
                        throwing_functions.insert(thisPrefix + "_" + fn->name->parts.back());
                    }
                }
            } else if (auto st = dynamic_cast<StructDef*>(item.get())) {
                if (st->name && !st->name->parts.empty()) {
                    std::string stName = st->name->parts.back();
                    symSet.insert(stName);
                    std::string mangledSt = thisPrefix + "_" + stName;
                    for (auto& mem : st->members) {
                        if (auto mfn = dynamic_cast<Function*>(mem.get())) {
                            if (mfn->name && !mfn->name->parts.empty()) {
                                struct_methods_[mangledSt].insert(mfn->name->parts.back());
                            }
                        }
                    }
                    if (st->ctor || st->default_ctor) {
                        struct_has_ctor_[mangledSt] = true;
                    }
                    collectStructFields(st, mangledSt);
                }
            } else if (auto un = dynamic_cast<UnionDef*>(item.get())) {
                if (un->name && !un->name->parts.empty()) {
                    symSet.insert(un->name->parts.back());
                    collectUnionFields(un, thisPrefix + "_" + un->name->parts.back());
                }
            } else if (auto en = dynamic_cast<EnumDef*>(item.get())) {
                if (en->name && !en->name->parts.empty()) {
                    symSet.insert(en->name->parts.back());
                    enum_sizes_[thisPrefix + "_" + en->name->parts.back()] =
                        en->underlying_type ? sizeofType(en->underlying_type.get()) : 4;
                }
            } else if (auto vd = dynamic_cast<VarDecl*>(item.get())) {
                for (const auto& it : vd->items) symSet.insert(it.name);
            } else if (auto childNs = dynamic_cast<NamespaceDecl*>(item.get())) {
                if (childNs->name && !childNs->name->parts.empty()) {
                    symSet.insert(childNs->name->parts.back());
                    collectNamespaceSymbols(childNs, thisPrefix);
                }
            }
        }
    }

    void resolveTypeNs(Type* t) {
        if (!t) return;
        if (t->base && !t->base->parts.empty()) {
            std::string resolved = resolveQualifiedParts(t->base->parts);
            t->base->parts = {resolved};
            t->base->is_absolute = false;
        }
        for (auto& mod : t->modifiers) {
            for (auto& p : mod.func_params) resolveTypeNs(p.get());
            resolveTypeNs(mod.func_return.get());
            resolveTypeNs(mod.throws_type.get());
        }
    }

    void resolveExprNs(Expr* expr) {
        if (!expr) return;
        switch (expr->kind) {
            case Expr::Kind::Ident: {
                if (expr->ident && !expr->ident->parts.empty()) {
                    std::string resolved = resolveQualifiedParts(expr->ident->parts);
                    bool isNsVar = !isShadowedByLocal(expr->ident->parts.back()) && isNamespaceVar(resolved);
                    if (expr->ident->parts.size() == 1 && expr->ident->is_absolute) {
                        if (resolved != expr->ident->parts[0]) {
                            expr->ident->parts = {resolved};
                            expr->ident->is_absolute = isNsVar;
                        }
                        break;
                    }
                    expr->ident->parts = {resolved};
                    expr->ident->is_absolute = isNsVar;
                }
                break;
            }
            case Expr::Kind::Postfix: {
                if (expr->postfix.base &&
                    expr->postfix.base->kind == Expr::Kind::Ident &&
                    expr->postfix.base->ident &&
                    expr->postfix.base->ident->parts.size() == 1) {
                    const std::string& firstPart = expr->postfix.base->ident->parts[0];
                    if (!isShadowedByLocal(firstPart) && ns_all_symbols_.count(firstPart) &&
                        !expr->postfix.ops.empty()) {
                        const auto& firstOp = expr->postfix.ops[0];
                        if ((firstOp.kind == Expr::PostfixOp::Kind::MemberAccess ||
                             firstOp.kind == Expr::PostfixOp::Kind::Call) &&
                            !firstOp.name.empty() &&
                            ns_all_symbols_[firstPart].count(firstOp.name)) {
                            std::string mangled = firstPart + "_" + firstOp.name;
                            std::string knownSt = resolveKnownStructName(mangled);
                            if (!knownSt.empty() && struct_has_ctor_.count(knownSt) &&
                                firstOp.kind == Expr::PostfixOp::Kind::Call) {
                                mangled = knownSt + "_construct";
                            }
                            expr->postfix.base->ident->parts = {mangled};
                            expr->postfix.base->ident->is_absolute = isNamespaceVar(mangled);
                            if (firstOp.kind == Expr::PostfixOp::Kind::MemberAccess) {
                                expr->postfix.ops.erase(expr->postfix.ops.begin());
                                if (expr->postfix.ops.empty()) {
                                    auto identExpr = std::move(expr->postfix.base);
                                    *expr = std::move(*identExpr);
                                    break;
                                }
                            }
                        }
                    }
                }

                resolveExprNs(expr->postfix.base.get());
                for (auto& op : expr->postfix.ops) {
                    for (auto& a : op.args) resolveExprNs(a.get());
                    if (op.index) resolveExprNs(op.index.get());
                }

                lowerArrowInPostfix(expr);
                if (tryLowerInterfaceMethodCall(expr)) {
                    break;
                }

                if (expr->postfix.base && expr->postfix.ops.size() >= 2) {
                    for (size_t i = 0; i + 1 < expr->postfix.ops.size(); ++i) {
                        const auto& memOp = expr->postfix.ops[i];
                        auto& callOp = expr->postfix.ops[i + 1];

                        bool isMemberOrArrow =
                            (memOp.kind == Expr::PostfixOp::Kind::MemberAccess ||
                             memOp.kind == Expr::PostfixOp::Kind::Arrow ||
                             memOp.kind == Expr::PostfixOp::Kind::SafeArrow);

                        if (isMemberOrArrow && callOp.kind == Expr::PostfixOp::Kind::Call) {
                            std::unique_ptr<Expr> receiverExpr;
                            if (i == 0) {
                                receiverExpr = cloneExpr(expr->postfix.base.get());
                            } else {
                                auto subPostfix = std::make_unique<Expr>();
                                subPostfix->kind = Expr::Kind::Postfix;
                                subPostfix->postfix.base = cloneExpr(expr->postfix.base.get());
                                for (size_t k = 0; k < i; ++k) {
                                    Expr::PostfixOp subOp;
                                    subOp.kind = expr->postfix.ops[k].kind;
                                    subOp.name = expr->postfix.ops[k].name;
                                    subOp.index = cloneExpr(expr->postfix.ops[k].index.get());
                                    for (auto& a : expr->postfix.ops[k].args) {
                                        subOp.args.push_back(cloneExpr(a.get()));
                                    }
                                    subPostfix->postfix.ops.push_back(std::move(subOp));
                                }
                                receiverExpr = std::move(subPostfix);
                            }

                            std::string structType = inferExprStructType(receiverExpr.get());
                            if (structType.empty() && receiverExpr &&
                                receiverExpr->kind == Expr::Kind::Ident &&
                                receiverExpr->ident && !receiverExpr->ident->parts.empty()) {
                                const std::string& rName = receiverExpr->ident->parts.back();
                                if (var_struct_types_.count(rName)) {
                                    structType = var_struct_types_.at(rName);
                                }
                            }
                            if (!structType.empty()) {
                                std::string resolvedSt = resolveKnownStructName(structType);
                                if (!resolvedSt.empty()) structType = resolvedSt;
                            }

                            bool isKnownMethod = (!structType.empty() &&
                                struct_methods_.count(structType) &&
                                struct_methods_.at(structType).count(memOp.name));

                            if (!isKnownMethod && !structType.empty()) {
                                bool isField = false;
                                if (struct_fields_.count(structType)) {
                                    for (const auto& f : struct_fields_.at(structType)) {
                                        if (f.name == memOp.name) {
                                            isField = true;
                                            break;
                                        }
                                    }
                                }
                                if (!isField) {
                                    isKnownMethod = true;
                                }
                            }

                            if (isKnownMethod) {
                                std::string mangledMethod = structType + "_" + memOp.name;
                                std::vector<std::unique_ptr<Expr>> newArgs;
                                newArgs.push_back(makeReceiverPointerExpr(receiverExpr.get()));
                                for (auto& a : callOp.args) {
                                    newArgs.push_back(std::move(a));
                                }
                                callOp.args = std::move(newArgs);

                                if (i == 0) {
                                    expr->postfix.base = makeIdentExpr(mangledMethod, false);
                                    expr->postfix.ops.erase(expr->postfix.ops.begin());
                                    break;
                                } else {
                                    auto callPostfix = std::make_unique<Expr>();
                                    callPostfix->kind = Expr::Kind::Postfix;
                                    callPostfix->postfix.base = makeIdentExpr(mangledMethod, false);
                                    Expr::PostfixOp directCall;
                                    directCall.kind = Expr::PostfixOp::Kind::Call;
                                    directCall.args = std::move(callOp.args);
                                    callPostfix->postfix.ops.push_back(std::move(directCall));

                                    if (i + 2 == expr->postfix.ops.size()) {
                                        *expr = std::move(*callPostfix);
                                    } else {
                                        expr->postfix.base = std::move(callPostfix);
                                        expr->postfix.ops.erase(expr->postfix.ops.begin(),
                                                                expr->postfix.ops.begin() + static_cast<long>(i + 2));
                                    }
                                    break;
                                }
                            }
                        }
                    }
                }

                if (expr->postfix.base &&
                    expr->postfix.base->kind == Expr::Kind::Ident &&
                    expr->postfix.base->ident &&
                    !expr->postfix.base->ident->parts.empty() &&
                    !expr->postfix.ops.empty() &&
                    expr->postfix.ops[0].kind == Expr::PostfixOp::Kind::Call) {
                    const std::string& calleeName = expr->postfix.base->ident->parts.back();
                    if (!isShadowedByLocal(calleeName)) {
                        std::string sName = resolveKnownStructName(calleeName);
                        if (!sName.empty() && struct_has_ctor_.count(sName)) {
                            expr->postfix.base->ident->parts = {sName + "_construct"};
                            expr->postfix.base->ident->is_absolute = false;
                        }
                    }
                }

                break;
            }
            case Expr::Kind::Unary:
            case Expr::Kind::Move:
                resolveExprNs(expr->unary.expr.get());
                break;
            case Expr::Kind::Try:
                resolveExprNs(expr->try_expr.expr.get());
                break;
            case Expr::Kind::Group:
                resolveExprNs(expr->group.expr.get());
                break;
            case Expr::Kind::Cast:
                resolveTypeNs(expr->cast.target.get());
                resolveExprNs(expr->cast.base.get());
                break;
            case Expr::Kind::Binary:
                resolveExprNs(expr->binary.lhs.get());
                resolveExprNs(expr->binary.rhs.get());
                break;
            case Expr::Kind::Assign:
                resolveExprNs(expr->assign.lhs.get());
                resolveExprNs(expr->assign.rhs.get());
                break;
            case Expr::Kind::Ternary:
                resolveExprNs(expr->ternary.cond.get());
                resolveExprNs(expr->ternary.then_expr.get());
                resolveExprNs(expr->ternary.else_expr.get());
                break;
            case Expr::Kind::New:
                if (expr->new_expr.type && !expr->new_expr.type->parts.empty()) {
                    std::string resolved = resolveQualifiedParts(expr->new_expr.type->parts);
                    expr->new_expr.type->parts = {resolved};
                    expr->new_expr.type->is_absolute = false;
                }
                for (auto& a : expr->new_expr.args) resolveExprNs(a.get());
                for (auto& d : expr->new_expr.array_dims) resolveExprNs(d.get());
                break;
            case Expr::Kind::StructInit:
                resolveTypeNs(expr->struct_init.type_name.get());
                for (auto& f : expr->struct_init.fields) resolveExprNs(f.second.get());
                break;
            case Expr::Kind::ArrayLiteral:
                for (auto& item : expr->array_items) resolveExprNs(item.get());
                break;
            case Expr::Kind::Intrinsic:
                resolveTypeNs(expr->intrinsic.type.get());
                for (auto& a : expr->intrinsic.args) resolveExprNs(a.get());
                break;
            default:
                break;
        }
    }

    void resolveStmtNs(Stmt* stmt) {
        if (!stmt) return;
        switch (stmt->kind) {
            case Stmt::Kind::Block:
                local_scopes_.push_back({});
                for (auto& s : stmt->block.stmts) resolveStmtNs(s.get());
                local_scopes_.pop_back();
                break;
            case Stmt::Kind::VarDecl:
                for (auto& it : stmt->var_decl.items) {
                    recordVarStructType(it.name, stmt->var_decl.type.get());
                    if (!local_scopes_.empty()) local_scopes_.back().insert(it.name);
                }
                resolveTypeNs(stmt->var_decl.type.get());
                for (auto& it : stmt->var_decl.items) {
                    resolveExprNs(it.init.get());
                    for (auto& a : it.args) resolveExprNs(a.get());
                }
                break;
            case Stmt::Kind::Return:
                resolveExprNs(stmt->return_values.get());
                break;
            case Stmt::Kind::ExprStmt:
                resolveExprNs(stmt->expr_stmt.get());
                break;
            case Stmt::Kind::If:
                resolveExprNs(stmt->if_stmt.cond.get());
                if (stmt->if_stmt.then_block) resolveStmtNs(stmt->if_stmt.then_block.get());
                for (auto& elif : stmt->if_stmt.elifs) {
                    resolveExprNs(elif.cond.get());
                    if (elif.block) resolveStmtNs(elif.block.get());
                }
                if (stmt->if_stmt.else_block) resolveStmtNs(stmt->if_stmt.else_block.get());
                break;
            case Stmt::Kind::While:
                resolveExprNs(stmt->while_stmt.cond.get());
                if (stmt->while_stmt.body) resolveStmtNs(stmt->while_stmt.body.get());
                break;
            case Stmt::Kind::DoStmt:
                if (stmt->do_stmt.body) resolveStmtNs(stmt->do_stmt.body.get());
                if (stmt->do_stmt.cond) resolveExprNs(stmt->do_stmt.cond.get());
                if (stmt->do_stmt.catch_body) resolveStmtNs(stmt->do_stmt.catch_body.get());
                break;
            case Stmt::Kind::SwitchCase:
                resolveExprNs(stmt->switch_stmt.expr.get());
                for (auto& c : stmt->switch_stmt.cases) {
                    for (auto& v : c.values) resolveExprNs(v.get());
                    if (c.body) resolveStmtNs(c.body.get());
                }
                break;
            case Stmt::Kind::Unsafe:
                if (stmt->unsafe_stmt.stmt) resolveStmtNs(stmt->unsafe_stmt.stmt.get());
                break;
            case Stmt::Kind::ThrowStmt:
                resolveExprNs(stmt->throw_stmt.expr.get());
                break;
            case Stmt::Kind::Drop:
                resolveExprNs(stmt->drop_stmt.expr.get());
                break;
            case Stmt::Kind::Wipe:
                resolveExprNs(stmt->wipe_stmt.expr.get());
                break;
            case Stmt::Kind::ArrayStream:
                resolveExprNs(stmt->array_stream.target.get());
                for (auto& src : stmt->array_stream.sources) resolveExprNs(src.get());
                break;
            default:
                break;
        }
    }

    std::unique_ptr<Stmt> makeDestructCallStmt(const std::string& varName, const std::string& structType) {
        auto callExpr = std::make_unique<Expr>();
        callExpr->kind = Expr::Kind::Postfix;
        callExpr->postfix.base = makeIdentExpr(structType + "_destruct", false);

        Expr::PostfixOp callOp;
        callOp.kind = Expr::PostfixOp::Kind::Call;
        callOp.args.push_back(makeRefExpr(varName));
        callExpr->postfix.ops.push_back(std::move(callOp));

        auto stmt = std::make_unique<Stmt>();
        stmt->kind = Stmt::Kind::ExprStmt;
        stmt->expr_stmt = std::move(callExpr);
        return stmt;
    }

    void flattenNodeWithNs(Node* node, std::vector<std::unique_ptr<Node>>& outDecls) {
        if (auto ns = dynamic_cast<NamespaceDecl*>(node)) {
            std::string nsName = (ns->name && !ns->name->parts.empty()) ? ns->name->parts.back() : "anon";
            std::string fullPrefix = qualifyNsName(nsName);
            ns_stack_.push_back({nsName, ns_all_symbols_[fullPrefix]});

            for (auto& item : ns->items) {
                flattenNodeWithNs(item.get(), outDecls);
                if (item) {
                    outDecls.push_back(std::move(item));
                }
            }

            ns_stack_.pop_back();
            return;
        }

        if (auto fn = dynamic_cast<Function*>(node)) {
            if (fn->name && !fn->name->parts.empty()) {
                std::string rawName = fn->name->parts.back();
                std::string qName = qualifyNsName(rawName);
                fn->name->parts = {qName};
                fn->name->is_absolute = false;
                if (fn->is_throws) {
                    throwing_functions.insert(qName);
                    throwing_functions.insert(rawName);
                }
                if (fn->return_types && fn->return_types->base && !fn->return_types->base->parts.empty()) {
                    std::string rJoined;
                    for (size_t i = 0; i < fn->return_types->base->parts.size(); ++i) {
                        if (i > 0) rJoined += "_";
                        rJoined += fn->return_types->base->parts[i];
                    }
                    std::string retStruct = resolveKnownStructName(rJoined);
                    if (!retStruct.empty()) {
                        func_return_struct_types_[qName] = retStruct;
                        func_return_struct_types_[rawName] = retStruct;
                    }
                }
            }
            resolveTypeNs(fn->return_types.get());
            resolveTypeNs(fn->throws_type.get());
            local_scopes_.clear();
            local_scopes_.push_back({});
            for (auto& p : fn->params) {
                resolveTypeNs(p.type.get());
                recordVarStructType(p.name, p.type.get());
                resolveExprNs(p.init.get());
                local_scopes_.back().insert(p.name);
            }
            if (fn->name && !fn->name->parts.empty()) {
                recordFunctionInterfaceMetadata(fn->name->parts.back(), fn);
            }
            if (fn->body) resolveStmtNs(fn->body.get());
            local_scopes_.clear();
        } else if (auto st = dynamic_cast<StructDef*>(node)) {
            std::string mangledStructName = "AnonymousStruct";
            if (st->name && !st->name->parts.empty()) {
                mangledStructName = qualifyNsName(st->name->parts.back());
                st->name->parts = {mangledStructName};
                st->name->is_absolute = false;
            }
            collectStructFields(st, mangledStructName);
            auto parentIt = struct_parent_iface_.find(mangledStructName);
            if (parentIt != struct_parent_iface_.end()) {
                emitStructVtableInstance(mangledStructName, parentIt->second, outDecls);
            }

            std::vector<std::unique_ptr<Node>> remainingMembers;
            for (auto& mem : st->members) {
                if (auto vd = dynamic_cast<VarDecl*>(mem.get())) {
                    resolveTypeNs(vd->type.get());
                    for (auto& it : vd->items) resolveExprNs(it.init.get());
                    remainingMembers.push_back(std::move(mem));
                } else if (auto mfn = dynamic_cast<Function*>(mem.get())) {
                    prepareStructMethod(mfn, mangledStructName);
                    resolveTypeNs(mfn->return_types.get());
                    resolveTypeNs(mfn->throws_type.get());
                    local_scopes_.clear();
                    local_scopes_.push_back({});
                    for (auto& p : mfn->params) {
                        resolveTypeNs(p.type.get());
                        recordVarStructType(p.name, p.type.get());
                        resolveExprNs(p.init.get());
                        local_scopes_.back().insert(p.name);
                    }
                    if (mfn->body) resolveStmtNs(mfn->body.get());
                    local_scopes_.clear();

                    outDecls.push_back(std::move(mem));
                } else if (auto nestedSt = dynamic_cast<StructDef*>(mem.get())) {
                    std::string nestedMangled = mangledStructName + "_" +
                        ((nestedSt->name && !nestedSt->name->parts.empty())
                             ? nestedSt->name->parts.back()
                             : "NestedStruct");
                    if (nestedSt->name) {
                        nestedSt->name->parts = {nestedMangled};
                        nestedSt->name->is_absolute = false;
                    }
                    flattenNodeWithNs(nestedSt, outDecls);
                    outDecls.push_back(std::move(mem));
                } else {
                    remainingMembers.push_back(std::move(mem));
                }
            }
            st->members = std::move(remainingMembers);

            if (st->ctor) {
                struct_has_ctor_[mangledStructName] = true;
                auto ctorFn = lowerConstructorToFunction(st->ctor.get(), mangledStructName);
                if (ctorFn) {
                    resolveTypeNs(ctorFn->return_types.get());
                    local_scopes_.clear();
                    local_scopes_.push_back({});
                    for (auto& p : ctorFn->params) {
                        resolveTypeNs(p.type.get());
                        recordVarStructType(p.name, p.type.get());
                        local_scopes_.back().insert(p.name);
                    }
                    if (ctorFn->body) resolveStmtNs(ctorFn->body.get());
                    local_scopes_.clear();
                    outDecls.push_back(std::move(ctorFn));
                }
            }

            if (st->dtor) {
                struct_has_dtor_[mangledStructName] = true;
                auto dtorFn = lowerDestructorToFunction(st->dtor.get(), mangledStructName);
                if (dtorFn) {
                    resolveTypeNs(dtorFn->return_types.get());
                    local_scopes_.clear();
                    local_scopes_.push_back({});
                    for (auto& p : dtorFn->params) {
                        resolveTypeNs(p.type.get());
                        recordVarStructType(p.name, p.type.get());
                        local_scopes_.back().insert(p.name);
                    }
                    if (dtorFn->body) resolveStmtNs(dtorFn->body.get());
                    local_scopes_.clear();
                    outDecls.push_back(std::move(dtorFn));
                }
            }

            if (st->default_ctor) {
                auto defCtorFn = lowerConstructorToFunction(st->default_ctor.get(), mangledStructName);
                if (defCtorFn) {
                    resolveTypeNs(defCtorFn->return_types.get());
                    local_scopes_.clear();
                    local_scopes_.push_back({});
                    for (auto& p : defCtorFn->params) {
                        resolveTypeNs(p.type.get());
                        recordVarStructType(p.name, p.type.get());
                        local_scopes_.back().insert(p.name);
                    }
                    if (defCtorFn->body) resolveStmtNs(defCtorFn->body.get());
                    local_scopes_.clear();
                    outDecls.push_back(std::move(defCtorFn));
                }
            }
        } else if (auto un = dynamic_cast<UnionDef*>(node)) {
            if (un->name && !un->name->parts.empty()) {
                std::string mUn = qualifyNsName(un->name->parts.back());
                un->name->parts = {mUn};
                un->name->is_absolute = false;
                for (auto& f : un->fields) resolveTypeNs(f.type.get());
                collectUnionFields(un, mUn);
            }
        } else if (auto en = dynamic_cast<EnumDef*>(node)) {
            if (en->name && !en->name->parts.empty()) {
                std::string mEn = qualifyNsName(en->name->parts.back());
                en->name->parts = {mEn};
                en->name->is_absolute = false;
                resolveTypeNs(en->underlying_type.get());
                enum_sizes_[mEn] = en->underlying_type ? sizeofType(en->underlying_type.get()) : 4;
            }
            for (auto& it : en->items) resolveExprNs(it.value.get());
        } else if (auto vd = dynamic_cast<VarDecl*>(node)) {
            for (auto& it : vd->items) {
                if (!currentNsPrefix().empty()) {
                    it.name = qualifyNsName(it.name);
                    ns_vars_.insert(it.name);
                }
                recordVarStructType(it.name, vd->type.get());
                resolveExprNs(it.init.get());
                for (auto& a : it.args) resolveExprNs(a.get());
            }
            resolveTypeNs(vd->type.get());
        }
    }

public:
    void lowerProgram(FileProgram* program) {
        if (!program) return;

        ns_stack_.clear();
        ns_all_symbols_.clear();
        ns_vars_.clear();
        local_scopes_.clear();
        throwing_functions.clear();
        struct_methods_.clear();
        pointer_struct_vars_.clear();
        struct_has_ctor_.clear();
        union_fields_.clear();
        enum_sizes_.clear();
        struct_fields_.clear();
        var_struct_types_.clear();
        func_return_struct_types_.clear();
        interfaces_.clear();
        struct_parent_iface_.clear();
        var_interface_types_.clear();
        emitted_iface_support_.clear();

        for (auto& node : program->decls) {
            if (auto func = dynamic_cast<Function*>(node.get())) {
                if (func->is_throws && func->name && !func->name->parts.empty()) {
                    throwing_functions.insert(func->name->parts.back());
                }
            } else if (auto iface = dynamic_cast<InterfaceDef*>(node.get())) {
                if (iface->name && !iface->name->parts.empty()) {
                    std::string ifaceName = iface->name->parts.back();
                    InterfaceMeta meta;
                    meta.name = ifaceName;
                    for (const auto& f : iface->fields) {
                        UnionDef::Field uf;
                        uf.type = cloneType(f.type.get());
                        uf.name = f.name;
                        meta.fields.push_back(std::move(uf));
                    }
                    for (const auto& m : iface->methods) {
                        InterfaceMethodMeta mm;
                        mm.name = m.name;
                        mm.mangledReturnType = (m.return_types && m.return_types->base && !m.return_types->base->parts.empty())
                            ? resolveQualifiedParts(m.return_types->base->parts) : "void";
                        mm.is_const = m.is_const;
                        mm.is_throws = m.is_throws;
                        for (const auto& p : m.params) {
                            std::string pt = (p.type && p.type->base && !p.type->base->parts.empty())
                                ? resolveQualifiedParts(p.type->base->parts) : "";
                            mm.paramTypes.push_back(pt);
                        }
                        meta.methods.push_back(std::move(mm));
                    }
                    interfaces_[ifaceName] = std::move(meta);
                }
            } else if (auto st = dynamic_cast<StructDef*>(node.get())) {
                if (st->name && !st->name->parts.empty()) {
                    collectStructTree(st, st->name->parts.back());
                    std::string stName = st->name->parts.back();
                    for (auto& mem : st->members) {
                        if (auto mfn = dynamic_cast<Function*>(mem.get())) {
                            if (mfn->name && !mfn->name->parts.empty()) {
                                struct_methods_[stName].insert(mfn->name->parts.back());
                            }
                        }
                    }
                    if (st->ctor || st->default_ctor) {
                        struct_has_ctor_[stName] = true;
                    }
                    collectStructFields(st, stName);
                }
            } else if (auto un = dynamic_cast<UnionDef*>(node.get())) {
                if (un->name && !un->name->parts.empty())
                    collectUnionFields(un, un->name->parts.back());
            } else if (auto en = dynamic_cast<EnumDef*>(node.get())) {
                if (en->name && !en->name->parts.empty())
                    enum_sizes_[en->name->parts.back()] =
                        en->underlying_type ? sizeofType(en->underlying_type.get()) : 4;
            } else if (auto ns = dynamic_cast<NamespaceDecl*>(node.get())) {
                collectNamespaceSymbols(ns, "");
            }
        }

        std::vector<std::unique_ptr<Node>> nextDecls;
        for (auto& node : program->decls) {
            if (auto ns = dynamic_cast<NamespaceDecl*>(node.get())) {
                flattenNodeWithNs(ns, nextDecls);
            } else {
                flattenNodeWithNs(node.get(), nextDecls);
                nextDecls.push_back(std::move(node));
            }
        }
        program->decls = std::move(nextDecls);

        for (auto& node : program->decls) {
            if (auto func = dynamic_cast<Function*>(node.get())) {
                lowerFunction(func);
            }
        }
    }
};

void LoweringEngine::lowerExpr(Expr* expr) {
    if (!expr) return;

    switch (expr->kind) {
        case Expr::Kind::Ident: {
            if (expr->ident && !expr->ident->parts.empty()) {
                std::string resolved = resolveQualifiedParts(expr->ident->parts);
                bool isNsVar = !isShadowedByLocal(expr->ident->parts.back()) && isNamespaceVar(resolved);
                if (expr->ident->parts.size() == 1 && expr->ident->is_absolute) {
                    if (resolved != expr->ident->parts[0]) {
                        expr->ident->parts = {resolved};
                        expr->ident->is_absolute = isNsVar;
                    }
                    break;
                }
                expr->ident->parts = {resolved};
                expr->ident->is_absolute = isNsVar;
            }
            break;
        }
        case Expr::Kind::Postfix: {
            lowerExpr(expr->postfix.base.get());

            bool isThrowingCall = false;
            if (expr->postfix.base &&
                expr->postfix.base->kind == Expr::Kind::Ident &&
                expr->postfix.base->ident &&
                !expr->postfix.base->ident->parts.empty()) {
                isThrowingCall = throwing_functions.count(expr->postfix.base->ident->parts.back()) > 0;
            }

            for (auto& op : expr->postfix.ops) {
                for (auto& arg : op.args) {
                    lowerExpr(arg.get());
                }
                if (op.index) {
                    lowerExpr(op.index.get());
                }
                if (op.kind == Expr::PostfixOp::Kind::Call && isThrowingCall) {
                    op.args.push_back(makeNullLiteral());
                    isThrowingCall = false;
                }
            }
            break;
        }
        case Expr::Kind::New:
            lowerNewExpr(expr);
            break;
        case Expr::Kind::Unary:
        case Expr::Kind::Move:
            lowerExpr(expr->unary.expr.get());
            break;
        case Expr::Kind::Try: {
            if (expr->try_expr.expr) {
                auto inner = std::move(expr->try_expr.expr);
                lowerExpr(inner.get());
                *expr = std::move(*inner);
            }
            break;
        }
        case Expr::Kind::Group:
            lowerExpr(expr->group.expr.get());
            break;
        case Expr::Kind::Binary:
            lowerExpr(expr->binary.lhs.get());
            lowerExpr(expr->binary.rhs.get());
            break;
        case Expr::Kind::Assign:
            lowerExpr(expr->assign.lhs.get());
            lowerExpr(expr->assign.rhs.get());
            break;
        case Expr::Kind::Ternary:
            lowerExpr(expr->ternary.cond.get());
            lowerExpr(expr->ternary.then_expr.get());
            lowerExpr(expr->ternary.else_expr.get());
            break;
        case Expr::Kind::Cast:
            lowerExpr(expr->cast.base.get());
            break;
        case Expr::Kind::StructInit:
            for (auto& f : expr->struct_init.fields) {
                lowerExpr(f.second.get());
            }
            break;
        case Expr::Kind::ArrayLiteral:
            for (auto& item : expr->array_items) {
                lowerExpr(item.get());
            }
            break;
        case Expr::Kind::Intrinsic: {
            if (expr->intrinsic.name == "sizeof") {
                if (expr->intrinsic.type) resolveTypeNs(expr->intrinsic.type.get());
                size_t sz = sizeofType(expr->intrinsic.type.get());

                auto lit = std::make_unique<Expr>();
                lit->kind = Expr::Kind::Literal;
                lit->file = expr->file;
                lit->line_start = expr->line_start;
                lit->column_start = expr->column_start;
                lit->literal = std::make_unique<Literal>();
                lit->literal->kind = Literal::Kind::Number;
                lit->literal->value = std::to_string(sz);
                *expr = std::move(*lit);
                break;
            }
            for (auto& a : expr->intrinsic.args) lowerExpr(a.get());
            break;
        }
        default:
            break;
    }
}

void LoweringEngine::lowerFunction(Function* func) {
    if (!func) return;
    bool was_throws = func->is_throws && func->throws_type;

    if (was_throws) {
        Function::Param errorParam;
        errorParam.type = std::move(func->throws_type);

        TypeModifier mod;
        mod.kind = TypeModifier::Kind::Pointer;
        errorParam.type->modifiers.push_back(std::move(mod));

        errorParam.name = "__throwed";
        errorParam.init = nullptr;

        func->params.push_back(std::move(errorParam));
    }

    for (const auto& p : func->params) {
        recordVarStructType(p.name, p.type.get());
    }

    current_return_type = func->return_types.get();
    std::string prevFuncName = current_func_name_;
    current_func_name_ = (func->name && !func->name->parts.empty()) ? func->name->parts.back() : "";

    if (func->body) {
        lowerStmt(func->body.get());
    }

    current_func_name_ = prevFuncName;

    if (was_throws) {
        func->is_throws = false;
        func->throws_type = nullptr;
    }
    current_return_type = nullptr;
}

void LoweringEngine::lowerStmt(Stmt* stmt) {
    if (!stmt) return;

    switch (stmt->kind) {
        case Stmt::Kind::ExprStmt: {
    std::vector<std::unique_ptr<Stmt>> ifaceAssignStmts;
    if (tryLowerInterfaceAssign(stmt->expr_stmt.get(), ifaceAssignStmts)) {
        auto blk = std::make_unique<Stmt>();
        blk->kind = Stmt::Kind::Block;
        for (auto& s : ifaceAssignStmts) {
            blk->block.stmts.push_back(std::move(s));
        }
        *stmt = std::move(*blk);
        break;
    }
    lowerExpr(stmt->expr_stmt.get());
    std::vector<std::unique_ptr<Stmt>> prefix;
    collectAndLowerInterfaceCallArgs(stmt->expr_stmt.get(), prefix);
    collectAndLowerCoalesceInExpr(stmt->expr_stmt.get(), prefix);
    if (!prefix.empty()) {
        auto blk = std::make_unique<Stmt>();
        blk->kind = Stmt::Kind::Block;
        for (auto& p : prefix) blk->block.stmts.push_back(std::move(p));
        auto selfCopy = std::make_unique<Stmt>();
        selfCopy->kind = Stmt::Kind::ExprStmt;
        selfCopy->expr_stmt = std::move(stmt->expr_stmt);
        blk->block.stmts.push_back(std::move(selfCopy));
        *stmt = std::move(*blk);
    }
    break;
}

case Stmt::Kind::Return: {
    lowerExpr(stmt->return_values.get());
    std::vector<std::unique_ptr<Stmt>> prefix;
    collectAndLowerInterfaceCallArgs(stmt->return_values.get(), prefix);
    collectAndLowerCoalesceInExpr(stmt->return_values.get(), prefix);

    auto retIt = func_return_iface_types_.find(current_func_name_);
    if (stmt->return_values && retIt != func_return_iface_types_.end() && !retIt->second.ifaceName.empty()) {
        const auto& rInfo = retIt->second;
        std::string retStruct = inferExprStructType(stmt->return_values.get());
        if (!retStruct.empty() &&
            retStruct != rInfo.ifaceName + "__FatPtr" &&
            retStruct != rInfo.ifaceName + "_VTable") {
            std::string resolvedSt = resolveKnownStructName(retStruct);
            if (!resolvedSt.empty()) retStruct = resolvedSt;

            std::string tmpName = nextIfaceTmpName("__iface_ret_");
            auto tmpBlock = buildFatPtrTempAndAssignStmts(
                tmpName,
                rInfo.ifaceName,
                retStruct,
                std::move(stmt->return_values)
            );
            for (auto& s : tmpBlock->block.stmts) {
                prefix.push_back(std::move(s));
            }
            stmt->return_values = rInfo.isPtr
                ? makeRefExpr(tmpName)
                : makeIdentExpr(tmpName, false);
        }
    }

    if (!prefix.empty()) {
        auto blk = std::make_unique<Stmt>();
        blk->kind = Stmt::Kind::Block;
        for (auto& p : prefix) blk->block.stmts.push_back(std::move(p));
        auto retStmt = std::make_unique<Stmt>();
        retStmt->kind = Stmt::Kind::Return;
        retStmt->return_values = std::move(stmt->return_values);
        blk->block.stmts.push_back(std::move(retStmt));
        *stmt = std::move(*blk);
    }
    break;
}


        case Stmt::Kind::ForIn: {
            lowerForInStmt(stmt);
            break;
        }
        case Stmt::Kind::VarDecl: {
            recordVarStructType("", stmt->var_decl.type.get());
            std::vector<std::unique_ptr<Stmt>> prefix;
            std::vector<std::unique_ptr<Stmt>> suffixCtorCalls;
            std::vector<std::unique_ptr<Stmt>> expandedDecls;

            for (auto& it : stmt->var_decl.items) {
                recordVarStructType(it.name, stmt->var_decl.type.get());
                bool isNewArrayAlloc = it.init && it.init->kind == Expr::Kind::New && !it.init->new_expr.array_dims.empty();

                if (isNewArrayAlloc) {
                    std::string typeName = (it.init->new_expr.type && !it.init->new_expr.type->parts.empty())
                        ? it.init->new_expr.type->parts.back() : "ptr";
                    
                    auto targetTypeObj = std::make_unique<Type>();
                    targetTypeObj->base = std::make_unique<QualifiedName>();
                    targetTypeObj->base->parts = {typeName};
                    size_t baseSize = sizeofType(targetTypeObj.get());

                    auto varDeclStmt = std::make_unique<Stmt>();
                    varDeclStmt->kind = Stmt::Kind::VarDecl;
                    VarDecl singleDecl;
                    singleDecl.type = cloneType(stmt->var_decl.type.get());
                    
                    VarDecl::Item declItem;
                    declItem.name = it.name;
                    declItem.init = std::move(it.init);
                    singleDecl.items.push_back(std::move(declItem));
                    varDeclStmt->var_decl = std::move(singleDecl);
                    
                    lowerStmt(varDeclStmt.get());
                    expandedDecls.push_back(std::move(varDeclStmt));

                    std::string idxVar = "__i_" + std::to_string(err_var_counter++);
                    auto idxDeclStmt = std::make_unique<Stmt>();
                    idxDeclStmt->kind = Stmt::Kind::VarDecl;
                    VarDecl idxVarDecl;
                    idxVarDecl.type = std::make_unique<Type>();
                    idxVarDecl.type->base = std::make_unique<QualifiedName>();
                    idxVarDecl.type->base->parts = {"i32"};
                    
                    VarDecl::Item idxItem;
                    idxItem.name = idxVar;
                    auto zeroLit = std::make_unique<Expr>();
                    zeroLit->kind = Expr::Kind::Literal;
                    zeroLit->literal = std::make_unique<Literal>();
                    zeroLit->literal->kind = Literal::Kind::Number;
                    zeroLit->literal->value = "0";
                    idxItem.init = std::move(zeroLit);
                    
                    idxVarDecl.items.push_back(std::move(idxItem));
                    idxDeclStmt->var_decl = std::move(idxVarDecl);
                    expandedDecls.push_back(std::move(idxDeclStmt));

                    auto whileStmt = std::make_unique<Stmt>();
                    whileStmt->kind = Stmt::Kind::While;

                    auto condExpr = std::make_unique<Expr>();
                    condExpr->kind = Expr::Kind::Binary;
                    condExpr->binary.op = BinaryOp::Lt;
                    condExpr->binary.lhs = makeIdentExpr(idxVar);
                    condExpr->binary.rhs = cloneExpr(varDeclStmt->var_decl.items[0].init->new_expr.array_dims[0].get());
                    whileStmt->while_stmt.cond = std::move(condExpr);

                    auto bodyBlock = std::make_unique<Stmt>();
                    bodyBlock->kind = Stmt::Kind::Block;

                    auto assignExpr = std::make_unique<Expr>();
                    assignExpr->kind = Expr::Kind::Assign;
                    assignExpr->assign.op = AssignOp::Assign;

                    auto indexAccess = std::make_unique<Expr>();
                    indexAccess->kind = Expr::Kind::Postfix;
                    indexAccess->postfix.base = makeIdentExpr(it.name);
                    Expr::PostfixOp indexOp;
                    indexOp.kind = Expr::PostfixOp::Kind::Index;
                    indexOp.index = makeIdentExpr(idxVar);
                    indexAccess->postfix.ops.push_back(std::move(indexOp));
                    assignExpr->assign.lhs = std::move(indexAccess);

                    auto allocCall = std::make_unique<Expr>();
                    allocCall->kind = Expr::Kind::Postfix;
                    allocCall->postfix.base = makeIdentExpr("__qalloc", false);
                    Expr::PostfixOp callOp;
                    callOp.kind = Expr::PostfixOp::Kind::Call;
                    auto sizeLit = std::make_unique<Expr>();
                    sizeLit->kind = Expr::Kind::Literal;
                    sizeLit->literal = std::make_unique<Literal>();
                    sizeLit->literal->kind = Literal::Kind::Number;
                    sizeLit->literal->value = std::to_string(baseSize);
                    callOp.args.push_back(std::move(sizeLit));
                    allocCall->postfix.ops.push_back(std::move(callOp));
                    assignExpr->assign.rhs = std::move(allocCall);

                    auto assignStmt = std::make_unique<Stmt>();
                    assignStmt->kind = Stmt::Kind::ExprStmt;
                    assignStmt->expr_stmt = std::move(assignExpr);
                    bodyBlock->block.stmts.push_back(std::move(assignStmt));

                    auto incAssign = std::make_unique<Expr>();
                    incAssign->kind = Expr::Kind::Assign;
                    incAssign->assign.op = AssignOp::Assign;
                    incAssign->assign.lhs = makeIdentExpr(idxVar);

                    auto addExpr = std::make_unique<Expr>();
                    addExpr->kind = Expr::Kind::Binary;
                    addExpr->binary.op = BinaryOp::Add;
                    addExpr->binary.lhs = makeIdentExpr(idxVar);
                    auto oneLit = std::make_unique<Expr>();
                    oneLit->kind = Expr::Kind::Literal;
                    oneLit->literal = std::make_unique<Literal>();
                    oneLit->literal->kind = Literal::Kind::Number;
                    oneLit->literal->value = "1";
                    addExpr->binary.rhs = std::move(oneLit);
                    incAssign->assign.rhs = std::move(addExpr);

                    auto incStmt = std::make_unique<Stmt>();
                    incStmt->kind = Stmt::Kind::ExprStmt;
                    incStmt->expr_stmt = std::move(incAssign);
                    bodyBlock->block.stmts.push_back(std::move(incStmt));

                    whileStmt->while_stmt.body = std::move(bodyBlock);
                    expandedDecls.push_back(std::move(whileStmt));

                } else {
                    if (it.init) {
                        lowerExpr(it.init.get());
                        collectAndLowerCoalesceInExpr(it.init.get(), prefix);
                        lowerConstructorCallInInit(it.name, it.init.get());

                        std::string ctorStruct;
                        if (isConstructCallExpr(it.init.get(), ctorStruct)) {
                            auto callStmt = std::make_unique<Stmt>();
                            callStmt->kind = Stmt::Kind::ExprStmt;
                            callStmt->expr_stmt = std::move(it.init);
                            suffixCtorCalls.push_back(std::move(callStmt));
                        }
                    }
                    for (auto& a : it.args) {
                        if (a) {
                            lowerExpr(a.get());
                            collectAndLowerCoalesceInExpr(a.get(), prefix);
                        }
                    }
                }
            }

            if (!expandedDecls.empty()) {
                auto blk = std::make_unique<Stmt>();
                blk->kind = Stmt::Kind::Block;
                for (auto& d : expandedDecls) {
                    blk->block.stmts.push_back(std::move(d));
                }
                *stmt = std::move(*blk);
            } else if (!prefix.empty() || !suffixCtorCalls.empty()) {
                auto blk = std::make_unique<Stmt>();
                blk->kind = Stmt::Kind::Block;
                for (auto& p : prefix) blk->block.stmts.push_back(std::move(p));
                auto declStmt = std::make_unique<Stmt>();
                declStmt->kind = Stmt::Kind::VarDecl;
                declStmt->var_decl = std::move(stmt->var_decl);
                blk->block.stmts.push_back(std::move(declStmt));
                for (auto& cStmt : suffixCtorCalls) {
                    blk->block.stmts.push_back(std::move(cStmt));
                }
                *stmt = std::move(*blk);
            }
            break;
        }

        /*case Stmt::Kind::Return: {
            lowerExpr(stmt->return_values.get());
            std::vector<std::unique_ptr<Stmt>> prefix;
            collectAndLowerCoalesceInExpr(stmt->return_values.get(), prefix);
            if (!prefix.empty()) {
                auto blk = std::make_unique<Stmt>();
                blk->kind = Stmt::Kind::Block;
                for (auto& p : prefix) blk->block.stmts.push_back(std::move(p));
                auto retStmt = std::make_unique<Stmt>();
                retStmt->kind = Stmt::Kind::Return;
                retStmt->return_values = std::move(stmt->return_values);
                blk->block.stmts.push_back(std::move(retStmt));
                *stmt = std::move(*blk);
            }
            break;
        }*/

        case Stmt::Kind::Block: {
            lowerStmtList(stmt->block.stmts);
            break;
        }

        case Stmt::Kind::If: {
            if (stmt->if_stmt.cond) lowerExpr(stmt->if_stmt.cond.get());
            if (stmt->if_stmt.then_block) lowerStmt(stmt->if_stmt.then_block.get());
            for (auto& elif : stmt->if_stmt.elifs) {
                if (elif.cond) lowerExpr(elif.cond.get());
                if (elif.block) lowerStmt(elif.block.get());
            }
            if (stmt->if_stmt.else_block) lowerStmt(stmt->if_stmt.else_block.get());
            break;
        }

        case Stmt::Kind::While: {
            if (stmt->while_stmt.cond) lowerExpr(stmt->while_stmt.cond.get());
            if (stmt->while_stmt.body) lowerStmt(stmt->while_stmt.body.get());
            break;
        }

        case Stmt::Kind::DoStmt: {
            if (stmt->do_stmt.iscatch) {
                std::string slotName = "__err_slot_" + std::to_string(err_var_counter++);
                std::string initVarName = slotName + "_init";
                std::string catchLabel = "__catch_" + std::to_string(label_counter);
                std::string endLabel = "__do_end_" + std::to_string(label_counter++);

                Type* errTypePtr = stmt->do_stmt.error_var.type.get();
                bool isPtrLike = isPointerLikeType(errTypePtr);

                std::unique_ptr<Expr> rawInit;
                if (!stmt->do_stmt.error_var.items.empty() && stmt->do_stmt.error_var.items[0].init) {
                    rawInit = std::move(stmt->do_stmt.error_var.items[0].init);
                } else if (isPtrLike) {
                    rawInit = makeNullLiteral();
                } else {
                    rawInit = createDefaultReturnExpr(errTypePtr);
                }

                auto desugaredBlock = std::make_unique<Stmt>();
                desugaredBlock->kind = Stmt::Kind::Block;

                VarDecl initDecl;
                initDecl.type = cloneType(errTypePtr);
                VarDecl::Item initItem;
                initItem.name = initVarName;
                initItem.init = std::move(rawInit);
                initDecl.items.push_back(std::move(initItem));

                auto initDeclStmt = std::make_unique<Stmt>();
                initDeclStmt->kind = Stmt::Kind::VarDecl;
                initDeclStmt->var_decl = std::move(initDecl);
                desugaredBlock->block.stmts.push_back(std::move(initDeclStmt));

                VarDecl slotDecl;
                slotDecl.type = cloneType(errTypePtr);
                VarDecl::Item slotItem;
                slotItem.name = slotName;
                slotItem.init = makeIdentExpr(initVarName);
                slotDecl.items.push_back(std::move(slotItem));

                auto slotDeclStmt = std::make_unique<Stmt>();
                slotDeclStmt->kind = Stmt::Kind::VarDecl;
                slotDeclStmt->var_decl = std::move(slotDecl);
                desugaredBlock->block.stmts.push_back(std::move(slotDeclStmt));

                std::vector<std::unique_ptr<Stmt>> bodyList;
                if (stmt->do_stmt.body) {
                    if (stmt->do_stmt.body->kind == Stmt::Kind::Block) {
                        for (auto& child : stmt->do_stmt.body->block.stmts) {
                            bodyList.push_back(std::move(child));
                        }
                    } else {
                        bodyList.push_back(std::move(stmt->do_stmt.body));
                    }
                }

                for (auto& s : bodyList) {
                    bool hasThrowCall = tryHandleStmtInDo(s.get(), slotName);
                    if (!hasThrowCall) {
                        lowerStmt(s.get());
                    }

                    desugaredBlock->block.stmts.push_back(std::move(s));

                    if (hasThrowCall) {
                        auto ifStmt = std::make_unique<Stmt>();
                        ifStmt->kind = Stmt::Kind::If;

                        auto condExpr = std::make_unique<Expr>();
                        condExpr->kind = Expr::Kind::Binary;
                        condExpr->binary.op = BinaryOp::Ne;
                        condExpr->binary.lhs = makeIdentExpr(slotName);
                        condExpr->binary.rhs = isPtrLike ? makeNullLiteral() : makeIdentExpr(initVarName);
                        ifStmt->if_stmt.cond = std::move(condExpr);

                        auto jumpStmt = std::make_unique<Stmt>();
                        jumpStmt->kind = Stmt::Kind::Jump;
                        jumpStmt->jump_target = catchLabel;

                        auto thenBlock = std::make_unique<Stmt>();
                        thenBlock->kind = Stmt::Kind::Block;
                        thenBlock->block.stmts.push_back(std::move(jumpStmt));
                        ifStmt->if_stmt.then_block = std::move(thenBlock);

                        desugaredBlock->block.stmts.push_back(std::move(ifStmt));
                    }
                }

                bool bodyEndsWithRet = false;
                for (auto it = bodyList.rbegin(); it != bodyList.rend(); ++it) {
                    if (!*it) continue;
                    if ((*it)->kind == Stmt::Kind::Label) continue;
                    bodyEndsWithRet = endsWithReturnStmt(it->get());
                    break;
                }

                if (!bodyEndsWithRet) {
                    auto jumpEnd = std::make_unique<Stmt>();
                    jumpEnd->kind = Stmt::Kind::Jump;
                    jumpEnd->jump_target = endLabel;
                    desugaredBlock->block.stmts.push_back(std::move(jumpEnd));
                }

                auto lblCatch = std::make_unique<Stmt>();
                lblCatch->kind = Stmt::Kind::Label;
                lblCatch->label = catchLabel;
                desugaredBlock->block.stmts.push_back(std::move(lblCatch));

                if (!stmt->do_stmt.error_var.items.empty()) {
                    stmt->do_stmt.error_var.items[0].init = makeIdentExpr(slotName);
                    auto errorVarStmt = std::make_unique<Stmt>();
                    errorVarStmt->kind = Stmt::Kind::VarDecl;
                    errorVarStmt->var_decl = std::move(stmt->do_stmt.error_var);
                    desugaredBlock->block.stmts.push_back(std::move(errorVarStmt));
                }

                bool catchEndsWithRet = false;
                if (stmt->do_stmt.catch_body) {
                    lowerStmt(stmt->do_stmt.catch_body.get());
                    catchEndsWithRet = endsWithReturnStmt(stmt->do_stmt.catch_body.get());
                    desugaredBlock->block.stmts.push_back(std::move(stmt->do_stmt.catch_body));
                }

                if (!catchEndsWithRet) {
                    auto jumpAfterCatch = std::make_unique<Stmt>();
                    jumpAfterCatch->kind = Stmt::Kind::Jump;
                    jumpAfterCatch->jump_target = endLabel;
                    desugaredBlock->block.stmts.push_back(std::move(jumpAfterCatch));
                }

                auto lblEnd = std::make_unique<Stmt>();
                lblEnd->kind = Stmt::Kind::Label;
                lblEnd->label = endLabel;
                desugaredBlock->block.stmts.push_back(std::move(lblEnd));

                *stmt = std::move(*desugaredBlock);
            }
            break;
        }

        case Stmt::Kind::SwitchCase: {
            if (stmt->switch_stmt.expr) lowerExpr(stmt->switch_stmt.expr.get());
            for (auto& c : stmt->switch_stmt.cases) {
                for (auto& v : c.values) lowerExpr(v.get());
                if (c.body) lowerStmt(c.body.get());
            }
            break;
        }

        case Stmt::Kind::Unsafe: {
            if (stmt->unsafe_stmt.stmt) lowerStmt(stmt->unsafe_stmt.stmt.get());
            break;
        }
        case Stmt::Kind::Drop:
            lowerDropStmt(stmt);
            break;
        case Stmt::Kind::Wipe:
            lowerWipeStmt(stmt);
            break;
        case Stmt::Kind::ThrowStmt: {
            auto assignExpr = std::make_unique<Expr>();
            assignExpr->kind = Expr::Kind::Assign;
            assignExpr->assign.op = AssignOp::Assign;

            auto lhsDeref = std::make_unique<Expr>();
            lhsDeref->kind = Expr::Kind::Unary;
            lhsDeref->unary.op = UnaryOp::Deref;
            lhsDeref->unary.expr = makeIdentExpr("__throwed");

            assignExpr->assign.lhs = std::move(lhsDeref);
            assignExpr->assign.rhs = std::move(stmt->throw_stmt.expr);

            auto storeStmt = std::make_unique<Stmt>();
            storeStmt->kind = Stmt::Kind::ExprStmt;
            storeStmt->expr_stmt = std::move(assignExpr);

            auto thenBlock = std::make_unique<Stmt>();
            thenBlock->kind = Stmt::Kind::Block;
            thenBlock->block.stmts.push_back(std::move(storeStmt));

            auto condExpr = std::make_unique<Expr>();
            condExpr->kind = Expr::Kind::Binary;
            condExpr->binary.op = BinaryOp::Ne;
            condExpr->binary.lhs = makeIdentExpr("__throwed");
            condExpr->binary.rhs = makeNullLiteral();

            auto ifStmt = std::make_unique<Stmt>();
            ifStmt->kind = Stmt::Kind::If;
            ifStmt->if_stmt.cond = std::move(condExpr);
            ifStmt->if_stmt.then_block = std::move(thenBlock);

            auto returnStmt = std::make_unique<Stmt>();
            returnStmt->kind = Stmt::Kind::Return;
            returnStmt->return_values = createDefaultReturnExpr(current_return_type);

            stmt->kind = Stmt::Kind::Block;
            stmt->block.stmts.clear();
            stmt->block.stmts.push_back(std::move(ifStmt));
            stmt->block.stmts.push_back(std::move(returnStmt));

            break;
        }

        default:
            break;
    }

}

void lowerAST(FileProgram* program) {
    LoweringEngine engine;
    engine.lowerProgram(program);
}
