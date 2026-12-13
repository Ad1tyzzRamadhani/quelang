#include "lowering_context.hpp"

void LoweringContext::reset() {
    current_return_type = nullptr;
    current_func_name_.clear();
    throwing_functions.clear();
    err_var_counter = 0;
    coalesce_counter = 0;
    stream_counter_ = 0;
    label_counter = 0;
    temp_var_counter = 0;
    iface_tmp_counter_ = 0;
    struct_has_dtor_.clear();
    struct_has_ctor_.clear();
    struct_methods_.clear();
    scope_dtor_stack_.clear();
    ns_stack_.clear();
    ns_vars_.clear();
    ns_all_symbols_.clear();
    local_scopes_.clear();
    stream_target_idx_vars_.clear();
    func_param_ifaces_.clear();
    func_return_iface_types_.clear();
    struct_fields_.clear();
    union_fields_.clear();
    enum_sizes_.clear();
    interfaces_.clear();
    struct_parent_iface_.clear();
    var_interface_types_.clear();
    emitted_iface_support_.clear();
    var_struct_types_.clear();
    func_return_struct_types_.clear();
    pointer_struct_vars_.clear();
    funcptr_types_.clear();
}

std::string LoweringContext::nextErrVarName() {
    return "__err_slot_" + std::to_string(err_var_counter++);
}

std::string LoweringContext::nextCoalesceVarName() {
    return "__coalesce_" + std::to_string(coalesce_counter++);
}

std::string LoweringContext::nextTempObjName() {
    return "__tmp_obj_" + std::to_string(temp_var_counter++);
}

std::string LoweringContext::nextIfaceTmpName(const std::string& prefix) {
    return prefix + std::to_string(iface_tmp_counter_++);
}

std::string LoweringContext::currentNsPrefix() const {
    if (ns_stack_.empty()) return "";
    std::string p = ns_stack_[0].prefix;
    for (size_t i = 1; i < ns_stack_.size(); ++i) {
        p += "_" + ns_stack_[i].prefix;
    }
    return p;
}

bool LoweringContext::isNamespaceVar(const std::string& name) const {
    return ns_vars_.count(name) > 0;
}

std::string LoweringContext::qualifyNsName(const std::string& name) const {
    std::string p = currentNsPrefix();
    if (p.empty()) return name;
    if (name.rfind(p + "_", 0) == 0) return name;
    return p + "_" + name;
}

bool LoweringContext::isShadowedByLocal(const std::string& name) const {
    for (auto it = local_scopes_.rbegin(); it != local_scopes_.rend(); ++it) {
        if (it->count(name)) return true;
    }
    return false;
}

size_t LoweringContext::arrayElemCount(const Type* t) const {
    if (!t) return 1;
    size_t n = 1;
    for (const auto& d : t->array_dims) {
        if (d && !d->value.empty()) {
            try { n *= std::stoull(d->value); } catch (...) {}
        }
    }
    return n;
}

namespace {
std::unique_ptr<Expr> makeIntLiteralExpr(int v) {
    auto e = std::make_unique<Expr>();
    e->kind = Expr::Kind::Literal;
    e->literal = std::make_unique<Literal>();
    e->literal->kind = Literal::Kind::Number;
    e->literal->value = std::to_string(v);
    return e;
}

std::unique_ptr<Stmt> makeAssignIndexStmt(
    const Expr* target,
    const std::string& idxVarName,
    std::unique_ptr<Expr> rhsExpr,
    const LoweringContext& ctx
) {
    auto lhs = std::make_unique<Expr>();
    lhs->kind = Expr::Kind::Postfix;
    lhs->postfix.base = ctx.cloneExpr(target);

    Expr::PostfixOp idxOp;
    idxOp.kind = Expr::PostfixOp::Kind::Index;
    idxOp.index = ctx.makeIdentExpr(idxVarName, false);
    lhs->postfix.ops.push_back(std::move(idxOp));

    auto assignExpr = std::make_unique<Expr>();
    assignExpr->kind = Expr::Kind::Assign;
    assignExpr->assign.op = AssignOp::Assign;
    assignExpr->assign.lhs = std::move(lhs);
    assignExpr->assign.rhs = std::move(rhsExpr);

    auto st = std::make_unique<Stmt>();
    st->kind = Stmt::Kind::ExprStmt;
    st->expr_stmt = std::move(assignExpr);
    return st;
}

std::unique_ptr<Stmt> makeIncVarStmt(const std::string& varName, const LoweringContext& ctx) {
    auto addExpr = std::make_unique<Expr>();
    addExpr->kind = Expr::Kind::Binary;
    addExpr->binary.op = BinaryOp::Add;
    addExpr->binary.lhs = ctx.makeIdentExpr(varName, false);
    addExpr->binary.rhs = makeIntLiteralExpr(1);

    auto assignExpr = std::make_unique<Expr>();
    assignExpr->kind = Expr::Kind::Assign;
    assignExpr->assign.op = AssignOp::Assign;
    assignExpr->assign.lhs = ctx.makeIdentExpr(varName, false);
    assignExpr->assign.rhs = std::move(addExpr);

    auto st = std::make_unique<Stmt>();
    st->kind = Stmt::Kind::ExprStmt;
    st->expr_stmt = std::move(assignExpr);
    return st;
}
} // namespace

std::unique_ptr<Stmt> LoweringContext::lowerArrayStreamToWhile(const Stmt* streamStmt) {
    auto outBlock = std::make_unique<Stmt>();
    outBlock->kind = Stmt::Kind::Block;
    if (!streamStmt || streamStmt->kind != Stmt::Kind::ArrayStream || !streamStmt->array_stream.target) {
        return outBlock;
    }

    const Expr* targetExpr = streamStmt->array_stream.target.get();

    std::string targetKey;
    if (targetExpr->kind == Expr::Kind::Ident && targetExpr->ident && !targetExpr->ident->parts.empty()) {
        targetKey = targetExpr->ident->parts.back();
    } else {
        targetKey = "__stream_expr_" + std::to_string(stream_counter_++);
    }

    std::string idxVar;
    auto existingIdx = stream_target_idx_vars_.find(targetKey);
    if (existingIdx == stream_target_idx_vars_.end()) {
        idxVar = "__stream_idx_" + std::to_string(stream_counter_++);
        stream_target_idx_vars_[targetKey] = idxVar;

        // int __stream_idx_K = 0; (hanya sekali per target)
        VarDecl idxDecl;
        idxDecl.type = makeNamedValueType("int");
        VarDecl::Item idxItem;
        idxItem.name = idxVar;
        idxItem.init = makeIntLiteralExpr(0);
        idxDecl.items.push_back(std::move(idxItem));

        auto idxDeclStmt = std::make_unique<Stmt>();
        idxDeclStmt->kind = Stmt::Kind::VarDecl;
        idxDeclStmt->var_decl = std::move(idxDecl);
        outBlock->block.stmts.push_back(std::move(idxDeclStmt));
    } else {
        idxVar = existingIdx->second;
    }

    for (const auto& srcPtr : streamStmt->array_stream.sources) {
        if (!srcPtr) continue;

        if (srcPtr->kind == Expr::Kind::ArrayLiteral && !srcPtr->array_items.empty()) {
            size_t n = srcPtr->array_items.size();
            std::string innerVar = "__stream_i_" + std::to_string(stream_counter_++);

            VarDecl iDecl;
            iDecl.type = makeNamedValueType("int");
            VarDecl::Item iItem;
            iItem.name = innerVar;
            iItem.init = makeIntLiteralExpr(0);
            iDecl.items.push_back(std::move(iItem));

            auto iDeclStmt = std::make_unique<Stmt>();
            iDeclStmt->kind = Stmt::Kind::VarDecl;
            iDeclStmt->var_decl = std::move(iDecl);
            outBlock->block.stmts.push_back(std::move(iDeclStmt));

            std::string arrTmp = "__stream_arr_" + std::to_string(stream_counter_++);
            VarDecl arrDecl;
            arrDecl.type = makeNamedValueType("ptr");
            VarDecl::Item arrItem;
            arrItem.name = arrTmp;
            arrItem.init = cloneExpr(srcPtr.get());
            arrDecl.items.push_back(std::move(arrItem));

            auto arrDeclStmt = std::make_unique<Stmt>();
            arrDeclStmt->kind = Stmt::Kind::VarDecl;
            arrDeclStmt->var_decl = std::move(arrDecl);
            outBlock->block.stmts.push_back(std::move(arrDeclStmt));

            auto cond = std::make_unique<Expr>();
            cond->kind = Expr::Kind::Binary;
            cond->binary.op = BinaryOp::Lt;
            cond->binary.lhs = makeIdentExpr(innerVar, false);
            cond->binary.rhs = makeIntLiteralExpr(static_cast<int>(n));

            auto srcElem = std::make_unique<Expr>();
            srcElem->kind = Expr::Kind::Postfix;
            srcElem->postfix.base = makeIdentExpr(arrTmp, false);
            Expr::PostfixOp srcIdxOp;
            srcIdxOp.kind = Expr::PostfixOp::Kind::Index;
            srcIdxOp.index = makeIdentExpr(innerVar, false);
            srcElem->postfix.ops.push_back(std::move(srcIdxOp));

            auto body = std::make_unique<Stmt>();
            body->kind = Stmt::Kind::Block;
            body->block.stmts.push_back(makeAssignIndexStmt(targetExpr, idxVar, std::move(srcElem), *this));
            body->block.stmts.push_back(makeIncVarStmt(idxVar, *this));
            body->block.stmts.push_back(makeIncVarStmt(innerVar, *this));

            auto whileSt = std::make_unique<Stmt>();
            whileSt->kind = Stmt::Kind::While;
            whileSt->while_stmt.cond = std::move(cond);
            whileSt->while_stmt.body = std::move(body);
            outBlock->block.stmts.push_back(std::move(whileSt));
        } else {
            std::string doneVar = "__stream_once_" + std::to_string(stream_counter_++);
            VarDecl dDecl;
            dDecl.type = makeNamedValueType("int");
            VarDecl::Item dItem;
            dItem.name = doneVar;
            dItem.init = makeIntLiteralExpr(0);
            dDecl.items.push_back(std::move(dItem));

            auto dDeclStmt = std::make_unique<Stmt>();
            dDeclStmt->kind = Stmt::Kind::VarDecl;
            dDeclStmt->var_decl = std::move(dDecl);
            outBlock->block.stmts.push_back(std::move(dDeclStmt));

            auto cond = std::make_unique<Expr>();
            cond->kind = Expr::Kind::Binary;
            cond->binary.op = BinaryOp::Lt;
            cond->binary.lhs = makeIdentExpr(doneVar, false);
            cond->binary.rhs = makeIntLiteralExpr(1);

            auto body = std::make_unique<Stmt>();
            body->kind = Stmt::Kind::Block;
            body->block.stmts.push_back(makeAssignIndexStmt(targetExpr, idxVar, cloneExpr(srcPtr.get()), *this));
            body->block.stmts.push_back(makeIncVarStmt(idxVar, *this));
            body->block.stmts.push_back(makeIncVarStmt(doneVar, *this));

            auto whileSt = std::make_unique<Stmt>();
            whileSt->kind = Stmt::Kind::While;
            whileSt->while_stmt.cond = std::move(cond);
            whileSt->while_stmt.body = std::move(body);
            outBlock->block.stmts.push_back(std::move(whileSt));
        }
    }

    return outBlock;
}


void LoweringContext::collectUnionFields(UnionDef* un, const std::string& mangledName) {
    if (!un) return;
    auto& list = union_fields_[mangledName];
    list.clear();
    for (const auto& f : un->fields) {
        std::string ft = (f.type && f.type->base && !f.type->base->parts.empty())
            ? resolveQualifiedParts(f.type->base->parts) : "";
        list.push_back({ft, isPointerLikeType(f.type.get()), arrayElemCount(f.type.get())});
    }
}

void LoweringContext::collectStructFields(StructDef* st, const std::string& mangledStructName) {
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

void LoweringContext::collectStructTree(StructDef* st, const std::string& mangledStructName) {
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

    collectStructFields(st, mangledStructName);
}

std::unique_ptr<Expr> LoweringContext::createDefaultReturnExpr(const Type* retType) const {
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

size_t LoweringContext::sizeofRaw(const std::string& name, bool isPtr, std::unordered_set<std::string>& seen) const {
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

size_t LoweringContext::sizeofType(const Type* t) const {
    if (!t || !t->base || t->base->parts.empty()) return 8;
    std::unordered_set<std::string> seen;
    std::string name = resolveQualifiedParts(t->base->parts);
    return sizeofRaw(name, isPointerLikeType(t), seen) * arrayElemCount(t);
}

std::string LoweringContext::resolveKnownStructName(const std::string& candidate) const {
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

std::string LoweringContext::resolveUnqualifiedInNs(const std::string& name) const {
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

std::string LoweringContext::resolveQualifiedParts(const std::vector<std::string>& parts) const {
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

bool LoweringContext::isInterfaceTypeName(const std::string& typeName, std::string& outIface) const {
    std::string resolved = resolveQualifiedParts({typeName});
    if (interfaces_.count(resolved)) {
        outIface = resolved;
        return true;
    }
    return false;
}

LoweringContext::FuncParamIfaceInfo LoweringContext::classifyInterfaceType(const Type* t) const {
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

void LoweringContext::recordFunctionInterfaceMetadata(const std::string& fnName, Function* fn) {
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

std::string LoweringContext::resolveInterfaceFromExpr(const Expr* expr, bool& outIsPointerToFatPtr) const {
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
                continue;
            }
            break;
        }
        outIsPointerToFatPtr = curPtr;
        return curIface;
    }

    return "";
}

std::unique_ptr<Expr> LoweringContext::buildFatPtrValueExpr(std::unique_ptr<Expr> targetExpr, bool isPointerToFatPtr) const {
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

std::unique_ptr<Stmt> LoweringContext::buildFatPtrTempAndAssignStmts(
    const std::string& tmpName,
    const std::string& ifaceName,
    const std::string& implStruct,
    std::unique_ptr<Expr> rawImplExpr
) const {
    auto blk = std::make_unique<Stmt>();
    blk->kind = Stmt::Kind::Block;

    VarDecl decl;
    decl.type = makeNamedValueType(ifaceName + "__FatPtr");
    VarDecl::Item item;
    item.name = tmpName;
    decl.items.push_back(std::move(item));

    auto declStmt = std::make_unique<Stmt>();
    declStmt->kind = Stmt::Kind::VarDecl;
    declStmt->var_decl = std::move(decl);
    blk->block.stmts.push_back(std::move(declStmt));

    std::unique_ptr<Expr> dataPtr = std::move(rawImplExpr);
    if (!isExprAlreadyPointer(dataPtr.get())) {
        auto refExpr = std::make_unique<Expr>();
        refExpr->kind = Expr::Kind::Unary;
        refExpr->unary.op = UnaryOp::Ref;
        refExpr->unary.expr = std::move(dataPtr);
        dataPtr = std::move(refExpr);
    }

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

TypeModifier LoweringContext::cloneTypeModifier(const TypeModifier& src) const {
    TypeModifier dst;
    dst.kind = src.kind;
    for (const auto& p : src.func_params) {
        dst.func_params.push_back(cloneType(p.get()));
    }
    dst.func_return = cloneType(src.func_return.get());
    dst.throws_type = cloneType(src.throws_type.get());
    return dst;
}

std::unique_ptr<Type> LoweringContext::cloneType(const Type* src) const {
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

std::unique_ptr<Expr> LoweringContext::cloneExpr(const Expr* src) const {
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

bool LoweringContext::isPointerLikeType(const Type* type) const {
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

std::unique_ptr<Type> LoweringContext::makePtrType() const {
    auto t = std::make_unique<Type>();
    t->base = std::make_unique<QualifiedName>();
    t->base->parts = {"ptr"};
    return t;
}

std::unique_ptr<Type> LoweringContext::makeNamedValueType(const std::string& typeName) const {
    auto t = std::make_unique<Type>();
    t->base = std::make_unique<QualifiedName>();
    t->base->parts = {typeName};
    return t;
}

std::unique_ptr<Type> LoweringContext::makeStructPointerType(const std::string& mangledStructName) const {
    auto t = std::make_unique<Type>();
    t->base = std::make_unique<QualifiedName>();
    t->base->parts.push_back(mangledStructName);
    t->base->is_absolute = false;

    TypeModifier ptrMod;
    ptrMod.kind = TypeModifier::Kind::Pointer;
    t->modifiers.push_back(std::move(ptrMod));
    return t;
}

std::unique_ptr<Type> LoweringContext::makeStructValueType(const std::string& mangledStructName) const {
    auto t = std::make_unique<Type>();
    t->base = std::make_unique<QualifiedName>();
    t->base->parts.push_back(mangledStructName);
    t->base->is_absolute = false;
    return t;
}

std::unique_ptr<Expr> LoweringContext::makeIdentExpr(const std::string& name, bool isAbs) const {
    auto expr = std::make_unique<Expr>();
    expr->kind = Expr::Kind::Ident;
    expr->ident = std::make_unique<QualifiedName>();
    expr->ident->parts.push_back(name);
    expr->ident->is_absolute = isAbs;
    return expr;
}

std::unique_ptr<Expr> LoweringContext::makeRefExpr(const std::string& name) const {
    auto refExpr = std::make_unique<Expr>();
    refExpr->kind = Expr::Kind::Unary;
    refExpr->unary.op = UnaryOp::Ref;
    refExpr->unary.expr = makeIdentExpr(name, false);
    return refExpr;
}

std::unique_ptr<Expr> LoweringContext::makeNullLiteral() const {
    auto nullLit = std::make_unique<Expr>();
    nullLit->kind = Expr::Kind::Literal;
    nullLit->literal = std::make_unique<Literal>();
    nullLit->literal->kind = Literal::Kind::Null;
    nullLit->literal->value = "null";
    return nullLit;
}

void LoweringContext::recordVarStructType(const std::string& varName, Type* type) {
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

std::string LoweringContext::getFieldStructType(const std::string& structName, const std::string& fieldName) const {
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

std::string LoweringContext::inferExprStructType(const Expr* expr) const {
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

bool LoweringContext::isExprAlreadyPointer(const Expr* expr) const {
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

std::unique_ptr<Expr> LoweringContext::makeReceiverPointerExpr(const Expr* receiver) const {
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

bool LoweringContext::isConstructCallExpr(const Expr* expr, std::string& outStructName) const {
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

void LoweringContext::lowerConstructorCallInInit(const std::string& targetVarName, Expr* initExpr) {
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

std::unique_ptr<Stmt> LoweringContext::makeDestructCallStmt(const std::string& varName, const std::string& structType) const {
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
