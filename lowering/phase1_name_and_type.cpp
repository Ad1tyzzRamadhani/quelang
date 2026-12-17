#include "phase1_name_and_type.hpp"

void NameAndTypePhase::collectNamespaceSymbols(NamespaceDecl* ns, const std::string& fullPrefix) {
    if (!ns) return;
    std::string nsName = (ns->name && !ns->name->parts.empty()) ? ns->name->parts.back() : "anon";
    std::string thisPrefix = fullPrefix.empty() ? nsName : (fullPrefix + "_" + nsName);
    auto& symSet = ctx_.ns_all_symbols_[thisPrefix];

    for (auto& item : ns->items) {
        if (auto fn = dynamic_cast<Function*>(item.get())) {
            if (fn->name && !fn->name->parts.empty()) {
                symSet.insert(fn->name->parts.back());
                if (fn->is_throws) {
                    ctx_.throwing_functions.insert(thisPrefix + "_" + fn->name->parts.back());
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
                            ctx_.struct_methods_[mangledSt].insert(mfn->name->parts.back());
                        }
                    }
                }
                if (st->ctor || st->default_ctor) {
                    ctx_.struct_has_ctor_[mangledSt] = true;
                }
                ctx_.collectStructFields(st, mangledSt);
            }
        } else if (auto un = dynamic_cast<UnionDef*>(item.get())) {
            if (un->name && !un->name->parts.empty()) {
                symSet.insert(un->name->parts.back());
                ctx_.collectUnionFields(un, thisPrefix + "_" + un->name->parts.back());
            }
        } else if (auto en = dynamic_cast<EnumDef*>(item.get())) {
            if (en->name && !en->name->parts.empty()) {
                symSet.insert(en->name->parts.back());
                ctx_.enum_sizes_[thisPrefix + "_" + en->name->parts.back()] =
                    en->underlying_type ? ctx_.sizeofType(en->underlying_type.get()) : 4;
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

void NameAndTypePhase::resolveTypeNs(Type* t) {
    if (!t) return;
    if (t->base && !t->base->parts.empty()) {
        std::string resolved = ctx_.resolveQualifiedParts(t->base->parts);
        t->base->parts = {resolved};
        t->base->is_absolute = false;
    }
    for (auto& mod : t->modifiers) {
        for (auto& p : mod.func_params) resolveTypeNs(p.get());
        resolveTypeNs(mod.func_return.get());
        resolveTypeNs(mod.throws_type.get());
    }
}

void NameAndTypePhase::resolveExprNs(Expr* expr) {
    if (!expr) return;
    switch (expr->kind) {
        case Expr::Kind::Ident: {
            if (expr->ident && !expr->ident->parts.empty()) {
                std::string resolved = ctx_.resolveQualifiedParts(expr->ident->parts);
                bool isNsVar = !ctx_.isShadowedByLocal(expr->ident->parts.back()) && ctx_.isNamespaceVar(resolved);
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
                if (!ctx_.isShadowedByLocal(firstPart) && ctx_.ns_all_symbols_.count(firstPart) &&
                    !expr->postfix.ops.empty()) {
                    const auto& firstOp = expr->postfix.ops[0];
                    if ((firstOp.kind == Expr::PostfixOp::Kind::MemberAccess ||
                         firstOp.kind == Expr::PostfixOp::Kind::Call) &&
                        !firstOp.name.empty() &&
                        ctx_.ns_all_symbols_[firstPart].count(firstOp.name)) {
                        std::string mangled = firstPart + "_" + firstOp.name;
                        std::string knownSt = ctx_.resolveKnownStructName(mangled);
                        if (!knownSt.empty() && ctx_.struct_has_ctor_.count(knownSt) &&
                            firstOp.kind == Expr::PostfixOp::Kind::Call) {
                            mangled = knownSt + "_construct";
                        }
                        expr->postfix.base->ident->parts = {mangled};
                        expr->postfix.base->ident->is_absolute = ctx_.isNamespaceVar(mangled);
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
            if (expr->postfix.base &&
    expr->postfix.base->kind == Expr::Kind::Ident &&
    expr->postfix.base->ident &&
    !expr->postfix.base->ident->parts.empty() &&
    !expr->postfix.ops.empty() &&
    expr->postfix.ops[0].kind == Expr::PostfixOp::Kind::Call) {

    const std::string& name = expr->postfix.base->ident->parts[0];
    auto it = g_simple_wraps.find(name);
    if (it != g_simple_wraps.end() && it->second.wrapper) {
        auto& callArgs = expr->postfix.ops[0].args;
        auto& wrapExpr = *it->second.wrapper;

        // Misal wrapper berbentuk `action_wrap(&action, 10)` -> prepend `callArgs` ke argumen `Call`
        if (wrapExpr.kind == Expr::Kind::Postfix && !wrapExpr.postfix.ops.empty()) {
            for (auto& op : wrapExpr.postfix.ops) {
                if (op.kind == Expr::PostfixOp::Kind::Call) {
                    callArgs.insert(
                        callArgs.end(),
                        std::make_move_iterator(op.args.begin()),
                        std::make_move_iterator(op.args.end()));
                    op.args = std::move(callArgs);
                    *expr = std::move(wrapExpr);
                    break;
                }
            }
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
                std::string resolved = ctx_.resolveQualifiedParts(expr->new_expr.type->parts);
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

void NameAndTypePhase::resolveStmtNs(Stmt* stmt) {
    if (!stmt) return;
    switch (stmt->kind) {
        case Stmt::Kind::Block:
            ctx_.local_scopes_.push_back({});
            for (auto& s : stmt->block.stmts) resolveStmtNs(s.get());
            ctx_.local_scopes_.pop_back();
            break;
        case Stmt::Kind::VarDecl:
            for (auto& it : stmt->var_decl.items) {
                ctx_.recordVarStructType(it.name, stmt->var_decl.type.get());
                if (!ctx_.local_scopes_.empty()) ctx_.local_scopes_.back().insert(it.name);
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
        case Stmt::Kind::ArrayStream: {
            resolveExprNs(stmt->array_stream.target.get());
            for (auto& src : stmt->array_stream.sources) resolveExprNs(src.get());
            auto lowered = ctx_.lowerArrayStreamToWhile(stmt);
            if (lowered) {
                *stmt = std::move(*lowered);
            }
            break;
        }
        default:
            break;
    }
}

void NameAndTypePhase::flattenNodeWithNs(Node* node, std::vector<std::unique_ptr<Node>>& outDecls) {
    if (auto ns = dynamic_cast<NamespaceDecl*>(node)) {
        std::string nsName = (ns->name && !ns->name->parts.empty()) ? ns->name->parts.back() : "anon";
        std::string fullPrefix = ctx_.qualifyNsName(nsName);
        ctx_.ns_stack_.push_back({nsName, ctx_.ns_all_symbols_[fullPrefix]});

        for (auto& item : ns->items) {
            flattenNodeWithNs(item.get(), outDecls);
            if (item) {
                outDecls.push_back(std::move(item));
            }
        }

        ctx_.ns_stack_.pop_back();
        return;
    }

    if (auto fn = dynamic_cast<Function*>(node)) {
        if (fn->name && !fn->name->parts.empty()) {
            std::string rawName = fn->name->parts.back();
            std::string qName = ctx_.qualifyNsName(rawName);
            fn->name->parts = {qName};
            fn->name->is_absolute = false;
            if (fn->is_throws) {
                ctx_.throwing_functions.insert(qName);
                ctx_.throwing_functions.insert(rawName);
            }
            if (fn->return_types && fn->return_types->base && !fn->return_types->base->parts.empty()) {
                std::string rJoined;
                for (size_t i = 0; i < fn->return_types->base->parts.size(); ++i) {
                    if (i > 0) rJoined += "_";
                    rJoined += fn->return_types->base->parts[i];
                }
                std::string retStruct = ctx_.resolveKnownStructName(rJoined);
                if (!retStruct.empty()) {
                    ctx_.func_return_struct_types_[qName] = retStruct;
                    ctx_.func_return_struct_types_[rawName] = retStruct;
                }
            }
        }
        resolveTypeNs(fn->return_types.get());
        resolveTypeNs(fn->throws_type.get());
        ctx_.local_scopes_.clear();
        ctx_.local_scopes_.push_back({});
        for (auto& p : fn->params) {
            resolveTypeNs(p.type.get());
            ctx_.recordVarStructType(p.name, p.type.get());
            resolveExprNs(p.init.get());
            ctx_.local_scopes_.back().insert(p.name);
        }
        if (fn->name && !fn->name->parts.empty()) {
            ctx_.recordFunctionInterfaceMetadata(fn->name->parts.back(), fn);
        }
        if (fn->body) resolveStmtNs(fn->body.get());
        ctx_.local_scopes_.clear();
    } else if (auto st = dynamic_cast<StructDef*>(node)) {
        std::string mangledStructName = "AnonymousStruct";
        if (st->name && !st->name->parts.empty()) {
            mangledStructName = ctx_.qualifyNsName(st->name->parts.back());
            st->name->parts = {mangledStructName};
            st->name->is_absolute = false;
        }
        ctx_.collectStructFields(st, mangledStructName);

        std::vector<std::unique_ptr<Node>> remainingMembers;
        for (auto& mem : st->members) {
            if (auto vd = dynamic_cast<VarDecl*>(mem.get())) {
                resolveTypeNs(vd->type.get());
                for (auto& it : vd->items) resolveExprNs(it.init.get());
                remainingMembers.push_back(std::move(mem));
            } else if (auto mfn = dynamic_cast<Function*>(mem.get())) {
                if (mfn->name && !mfn->name->parts.empty()) {
                    std::string rawMethodName = mfn->name->parts.back();
                    std::string mangledMethodName = mangledStructName + "_" + rawMethodName;
                    mfn->name->parts = {mangledMethodName};
                    mfn->name->is_absolute = false;
                    ctx_.recordFunctionInterfaceMetadata(mangledMethodName, mfn);
                    if (mfn->is_throws) {
                        ctx_.throwing_functions.insert(mangledMethodName);
                        ctx_.throwing_functions.insert(rawMethodName);
                    }
                    if (mfn->return_types && mfn->return_types->base && !mfn->return_types->base->parts.empty()) {
                        std::string rJoined;
                        for (size_t i = 0; i < mfn->return_types->base->parts.size(); ++i) {
                            if (i > 0) rJoined += "_";
                            rJoined += mfn->return_types->base->parts[i];
                        }
                        std::string retStruct = ctx_.resolveKnownStructName(rJoined);
                        if (!retStruct.empty()) {
                            ctx_.func_return_struct_types_[mangledMethodName] = retStruct;
                        }
                    }
                }
                resolveTypeNs(mfn->return_types.get());
                resolveTypeNs(mfn->throws_type.get());
                ctx_.local_scopes_.clear();
                ctx_.local_scopes_.push_back({});
                for (auto& p : mfn->params) {
                    resolveTypeNs(p.type.get());
                    ctx_.recordVarStructType(p.name, p.type.get());
                    resolveExprNs(p.init.get());
                    ctx_.local_scopes_.back().insert(p.name);
                }
                if (mfn->body) resolveStmtNs(mfn->body.get());
                ctx_.local_scopes_.clear();
                remainingMembers.push_back(std::move(mem));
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
    } else if (auto un = dynamic_cast<UnionDef*>(node)) {
        if (un->name && !un->name->parts.empty()) {
            std::string mUn = ctx_.qualifyNsName(un->name->parts.back());
            un->name->parts = {mUn};
            un->name->is_absolute = false;
            for (auto& f : un->fields) resolveTypeNs(f.type.get());
            ctx_.collectUnionFields(un, mUn);
        }
    } else if (auto en = dynamic_cast<EnumDef*>(node)) {
        if (en->name && !en->name->parts.empty()) {
            std::string mEn = ctx_.qualifyNsName(en->name->parts.back());
            en->name->parts = {mEn};
            en->name->is_absolute = false;
            resolveTypeNs(en->underlying_type.get());
            ctx_.enum_sizes_[mEn] = en->underlying_type ? ctx_.sizeofType(en->underlying_type.get()) : 4;
        }
        for (auto& it : en->items) resolveExprNs(it.value.get());
    } else if (auto vd = dynamic_cast<VarDecl*>(node)) {
        for (auto& it : vd->items) {
            if (!ctx_.currentNsPrefix().empty()) {
                it.name = ctx_.qualifyNsName(it.name);
                ctx_.ns_vars_.insert(it.name);
            }
            ctx_.recordVarStructType(it.name, vd->type.get());
            resolveExprNs(it.init.get());
            for (auto& a : it.args) resolveExprNs(a.get());
        }
        resolveTypeNs(vd->type.get());
    }
}

void NameAndTypePhase::run(FileProgram* program) {
    if (!program) return;
    g_simple_wraps.clear();
    std::vector<std::unique_ptr<Node>> kept;
    for (auto& node : program->decls) {
        if (auto wb = dynamic_cast<WrapBinding*>(node.get())) {
            if (wb->target && !wb->target->parts.empty() && wb->wrapper) {
                std::string target = ctx_.resolveQualifiedParts(wb->target->parts);
                resolveExprNs(wb->wrapper.get());
                g_simple_wraps[target] = {wb->params, std::move(wb->wrapper)};
            }
            continue;
        }
        kept.push_back(std::move(node));
    }
    program->decls = std::move(kept);

    for (auto& node : program->decls) {
        if (auto func = dynamic_cast<Function*>(node.get())) {
            if (func->is_throws && func->name && !func->name->parts.empty()) {
                ctx_.throwing_functions.insert(func->name->parts.back());
            }
        } else if (auto iface = dynamic_cast<InterfaceDef*>(node.get())) {
            if (iface->name && !iface->name->parts.empty()) {
                std::string ifaceName = iface->name->parts.back();
                LoweringContext::InterfaceMeta meta;
                meta.name = ifaceName;
                for (const auto& f : iface->fields) {
                    UnionDef::Field uf;
                    uf.type = ctx_.cloneType(f.type.get());
                    uf.name = f.name;
                    meta.fields.push_back(std::move(uf));
                }
                for (const auto& m : iface->methods) {
                    LoweringContext::InterfaceMethodMeta mm;
                    mm.name = m.name;
                    mm.mangledReturnType = (m.return_types && m.return_types->base && !m.return_types->base->parts.empty())
                        ? ctx_.resolveQualifiedParts(m.return_types->base->parts) : "void";
                    mm.is_const = m.is_const;
                    mm.is_throws = m.is_throws;
                    for (const auto& p : m.params) {
                        std::string pt = (p.type && p.type->base && !p.type->base->parts.empty())
                            ? ctx_.resolveQualifiedParts(p.type->base->parts) : "";
                        mm.paramTypes.push_back(pt);
                    }
                    meta.methods.push_back(std::move(mm));
                }
                ctx_.interfaces_[ifaceName] = std::move(meta);
            }
        } else if (auto st = dynamic_cast<StructDef*>(node.get())) {
            if (st->name && !st->name->parts.empty()) {
                ctx_.collectStructTree(st, st->name->parts.back());
                std::string stName = st->name->parts.back();
                for (auto& mem : st->members) {
                    if (auto mfn = dynamic_cast<Function*>(mem.get())) {
                        if (mfn->name && !mfn->name->parts.empty()) {
                            ctx_.struct_methods_[stName].insert(mfn->name->parts.back());
                        }
                    }
                }
                if (st->ctor || st->default_ctor) {
                    ctx_.struct_has_ctor_[stName] = true;
                }
                ctx_.collectStructFields(st, stName);
            }
        } else if (auto un = dynamic_cast<UnionDef*>(node.get())) {
            if (un->name && !un->name->parts.empty())
                ctx_.collectUnionFields(un, un->name->parts.back());
        } else if (auto en = dynamic_cast<EnumDef*>(node.get())) {
            if (en->name && !en->name->parts.empty())
                ctx_.enum_sizes_[en->name->parts.back()] =
                    en->underlying_type ? ctx_.sizeofType(en->underlying_type.get()) : 4;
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
}
