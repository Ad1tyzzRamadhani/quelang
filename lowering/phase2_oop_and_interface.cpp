#include "phase2_oop_and_interface.hpp"

std::unique_ptr<Function> OopAndInterfacePhase::lowerConstructorToFunction(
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
    thisParam.type = ctx_.makeStructPointerType(mangledStructName);
    thisParam.name = "this";
    thisParam.init = nullptr;
    fn->params.push_back(std::move(thisParam));

    for (auto& p : ctor->params) {
        Function::Param copiedParam;
        copiedParam.type = ctx_.cloneType(p.type.get());
        copiedParam.name = p.name;
        copiedParam.init = ctx_.cloneExpr(p.init.get());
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

static bool isPlainStructValueDecl(Type* type, const VarDecl::Item& item) {
    if (!type || !type->base || type->base->parts.empty()) return false;
    if (!type->modifiers.empty()) return false;
    if (type->is_array || type->unsized_array) return false;
    if (item.is_array || !type->array_dims.empty()) return false;
    if (item.init || !item.args.empty()) return false;
    return true;
}

void OopAndInterfacePhase::collectAndLowerDirectConstructors(
    std::unique_ptr<Expr>& expr,
    std::vector<std::unique_ptr<Stmt>>& prefixStmts
) {
    if (!expr) return;

    // 1. Rekursi ke child expression dulu (bottom-up) agar constructor bersarang
    //    seperti Outer(Inner(1)) diturunkan dari dalam ke luar.
    switch (expr->kind) {
        case Expr::Kind::Unary:
        case Expr::Kind::Move:
            collectAndLowerDirectConstructors(expr->unary.expr, prefixStmts);
            break;
        case Expr::Kind::Try:
            collectAndLowerDirectConstructors(expr->try_expr.expr, prefixStmts);
            break;
        case Expr::Kind::Group:
            collectAndLowerDirectConstructors(expr->group.expr, prefixStmts);
            break;
        case Expr::Kind::Cast:
            collectAndLowerDirectConstructors(expr->cast.base, prefixStmts);
            break;
        case Expr::Kind::Binary:
            collectAndLowerDirectConstructors(expr->binary.lhs, prefixStmts);
            collectAndLowerDirectConstructors(expr->binary.rhs, prefixStmts);
            break;
        case Expr::Kind::Assign:
            collectAndLowerDirectConstructors(expr->assign.lhs, prefixStmts);
            collectAndLowerDirectConstructors(expr->assign.rhs, prefixStmts);
            break;
        case Expr::Kind::Ternary:
            collectAndLowerDirectConstructors(expr->ternary.cond, prefixStmts);
            collectAndLowerDirectConstructors(expr->ternary.then_expr, prefixStmts);
            collectAndLowerDirectConstructors(expr->ternary.else_expr, prefixStmts);
            break;
        case Expr::Kind::Postfix:
            collectAndLowerDirectConstructors(expr->postfix.base, prefixStmts);
            for (auto& op : expr->postfix.ops) {
                if (op.index) collectAndLowerDirectConstructors(op.index, prefixStmts);
                for (auto& arg : op.args) {
                    collectAndLowerDirectConstructors(arg, prefixStmts);
                }
            }
            break;
        case Expr::Kind::New:
            for (auto& a : expr->new_expr.args) collectAndLowerDirectConstructors(a, prefixStmts);
            for (auto& d : expr->new_expr.array_dims) collectAndLowerDirectConstructors(d, prefixStmts);
            break;
        case Expr::Kind::StructInit:
            for (auto& f : expr->struct_init.fields) collectAndLowerDirectConstructors(f.second, prefixStmts);
            break;
        case Expr::Kind::ArrayLiteral:
            for (auto& item : expr->array_items) collectAndLowerDirectConstructors(item, prefixStmts);
            break;
        case Expr::Kind::Intrinsic:
            for (auto& a : expr->intrinsic.args) collectAndLowerDirectConstructors(a, prefixStmts);
            break;
        default:
            break;
    }

    // 2. Cek apakah `expr` sendiri adalah pemanggilan constructor: `StructName(args...)`
    if (expr->kind != Expr::Kind::Postfix || expr->postfix.ops.empty()) return;
    if (expr->postfix.ops[0].kind != Expr::PostfixOp::Kind::Call) return;
    if (!expr->postfix.base ||
        expr->postfix.base->kind != Expr::Kind::Ident ||
        !expr->postfix.base->ident ||
        expr->postfix.base->ident->parts.empty()) {
        return;
    }

    const std::string& rawName = expr->postfix.base->ident->parts.back();
    if (ctx_.isShadowedByLocal(rawName)) return;

    std::string sName = ctx_.resolveKnownStructName(rawName);
    if (sName.empty() || !ctx_.struct_has_ctor_.count(sName)) return;

    // 3. Buat temporary struct di prefixStmts: `sName __ctor_tmp_k;`
    std::string tmpName = ctx_.nextIfaceTmpName("__ctor_tmp_");
    ctx_.var_struct_types_[tmpName] = sName;

    VarDecl tmpDecl;
    tmpDecl.visibility = Visibility::Private;
    tmpDecl.type = ctx_.makeNamedValueType(sName);
    VarDecl::Item tmpItem;
    tmpItem.name = tmpName;
    tmpDecl.items.push_back(std::move(tmpItem));

    auto stDecl = std::make_unique<Stmt>();
    stDecl->kind = Stmt::Kind::VarDecl;
    stDecl->var_decl = std::move(tmpDecl);
    prefixStmts.push_back(std::move(stDecl));

    // 4. Emit `sName_construct(&__ctor_tmp_k, args...);` ke prefixStmts
    auto ctorCall = std::make_unique<Expr>();
    ctorCall->kind = Expr::Kind::Postfix;
    ctorCall->postfix.base = ctx_.makeIdentExpr(sName + "_construct", false);

    Expr::PostfixOp callOp;
    callOp.kind = Expr::PostfixOp::Kind::Call;
    callOp.args.push_back(ctx_.makeRefExpr(tmpName));
    for (auto& a : expr->postfix.ops[0].args) {
        callOp.args.push_back(std::move(a));
    }
    ctorCall->postfix.ops.push_back(std::move(callOp));

    auto stCall = std::make_unique<Stmt>();
    stCall->kind = Stmt::Kind::ExprStmt;
    stCall->expr_stmt = std::move(ctorCall);
    prefixStmts.push_back(std::move(stCall));

    // 5. Ganti ekspresi constructor menjadi `__ctor_tmp_k` (pertahankan postfix lanjutan jika ada)
    if (expr->postfix.ops.size() == 1) {
        expr = ctx_.makeIdentExpr(tmpName, false);
    } else {
        expr->postfix.base = ctx_.makeIdentExpr(tmpName, false);
        expr->postfix.ops.erase(expr->postfix.ops.begin());
    }
}

void OopAndInterfacePhase::lowerParamDefaultInits(
    std::vector<Function::Param>& params,
    std::vector<std::unique_ptr<Stmt>>& prefixStmts
) {
    for (auto& p : params) {
        ctx_.recordVarStructType(p.name, p.type.get());
        if (p.init) {
            collectAndLowerDirectConstructors(p.init, prefixStmts);
            lowerExpr(p.init.get());
            collectAndLowerInterfaceCallArgs(p.init.get(), prefixStmts);
        }
    }
}

bool OopAndInterfacePhase::hasZeroArgConstructor(const std::string& structName) const {
    if (structName.empty()) return false;
    std::string resolved = ctx_.resolveKnownStructName(structName);
    std::string target = resolved.empty() ? structName : resolved;
    return ctx_.struct_has_ctor_.count(target) > 0;
}

std::unique_ptr<Stmt> OopAndInterfacePhase::buildDefaultCtorCallStmt(
    const std::string& structName,
    std::unique_ptr<Expr> targetPtrExpr
) {
    std::string resolved = ctx_.resolveKnownStructName(structName);
    std::string target = resolved.empty() ? structName : resolved;

    auto callExpr = std::make_unique<Expr>();
    callExpr->kind = Expr::Kind::Postfix;
    callExpr->postfix.base = ctx_.makeIdentExpr(target + "_construct", false);

    Expr::PostfixOp callOp;
    callOp.kind = Expr::PostfixOp::Kind::Call;
    callOp.args.push_back(std::move(targetPtrExpr));
    callExpr->postfix.ops.push_back(std::move(callOp));

    auto callStmt = std::make_unique<Stmt>();
    callStmt->kind = Stmt::Kind::ExprStmt;
    callStmt->expr_stmt = std::move(callExpr);
    return callStmt;
}

void OopAndInterfacePhase::injectFieldDefaultConstructors(
    Function* ctorFn,
    StructDef* st,
    const std::string& mangledStructName
) {
    if (!ctorFn || !st) return;

    if (!ctorFn->body) {
        ctorFn->body = std::make_unique<Stmt>();
        ctorFn->body->kind = Stmt::Kind::Block;
    }
    if (ctorFn->body->kind != Stmt::Kind::Block) return;

    std::vector<std::unique_ptr<Stmt>> fieldInitStmts;

    for (const auto& mem : st->members) {
        auto vd = dynamic_cast<VarDecl*>(mem.get());
        if (!vd || vd->is_static || vd->is_extern || !vd->type || !vd->type->base) continue;
        if (!vd->type->modifiers.empty() || vd->type->is_array || vd->type->unsized_array) continue;

        std::string fieldTypeName = vd->type->base->parts.back();
        if (!hasZeroArgConstructor(fieldTypeName)) continue;

        for (const auto& item : vd->items) {
            if (!isPlainStructValueDecl(vd->type.get(), item)) continue;
            // Buat ekspresi `&((*this).fieldName)`
            auto thisIdent = std::make_unique<Expr>();
            thisIdent->kind = Expr::Kind::Ident;
            thisIdent->ident = std::make_unique<QualifiedName>();
            thisIdent->ident->parts = {"this"};

            auto thisDeref = std::make_unique<Expr>();
            thisDeref->kind = Expr::Kind::Unary;
            thisDeref->unary.op = UnaryOp::Deref;
            thisDeref->unary.expr = std::move(thisIdent);

            auto fieldAccess = std::make_unique<Expr>();
            fieldAccess->kind = Expr::Kind::Postfix;
            fieldAccess->postfix.base = std::move(thisDeref);
            Expr::PostfixOp memOp;
            memOp.kind = Expr::PostfixOp::Kind::MemberAccess;
            memOp.name = item.name;
            fieldAccess->postfix.ops.push_back(std::move(memOp));

            auto fieldAddr = std::make_unique<Expr>();
            fieldAddr->kind = Expr::Kind::Unary;
            fieldAddr->unary.op = UnaryOp::Ref;
            fieldAddr->unary.expr = std::move(fieldAccess);

            fieldInitStmts.push_back(buildDefaultCtorCallStmt(fieldTypeName, std::move(fieldAddr)));
        }
    }

    if (!fieldInitStmts.empty()) {
        auto& bodyStmts = ctorFn->body->block.stmts;
        bodyStmts.insert(
            bodyStmts.begin(),
            std::make_move_iterator(fieldInitStmts.begin()),
            std::make_move_iterator(fieldInitStmts.end())
        );
    }
    (void)mangledStructName;
}

void OopAndInterfacePhase::rewriteCapturesInStmt(
    Stmt* stmt,
    const std::string& thisParamName,
    const std::unordered_map<std::string, bool>& captureByRef
) {
    if (!stmt) return;

    auto rewriteExpr = [&](auto& self, Expr* e) -> void {
        if (!e) return;

        if (e->kind == Expr::Kind::Ident && e->ident && e->ident->parts.size() == 1 && !e->ident->is_absolute) {
            const std::string& varName = e->ident->parts[0];
            auto it = captureByRef.find(varName);
            if (it != captureByRef.end()) {
                // Ubah `x` menjadi `(*this).x` (atau `*((*this).y)` bila by_ref)
                auto thisIdent = std::make_unique<Expr>();
                thisIdent->kind = Expr::Kind::Ident;
                thisIdent->ident = std::make_unique<QualifiedName>();
                thisIdent->ident->parts = {thisParamName};

                auto thisDeref = std::make_unique<Expr>();
                thisDeref->kind = Expr::Kind::Unary;
                thisDeref->unary.op = UnaryOp::Deref;
                thisDeref->unary.expr = std::move(thisIdent);

                auto fieldAccess = std::make_unique<Expr>();
                fieldAccess->kind = Expr::Kind::Postfix;
                fieldAccess->postfix.base = std::move(thisDeref);
                Expr::PostfixOp memOp;
                memOp.kind = Expr::PostfixOp::Kind::MemberAccess;
                memOp.name = varName;
                fieldAccess->postfix.ops.push_back(std::move(memOp));

                if (it->second) {
                    auto capDeref = std::make_unique<Expr>();
                    capDeref->kind = Expr::Kind::Unary;
                    capDeref->unary.op = UnaryOp::Deref;
                    capDeref->unary.expr = std::move(fieldAccess);
                    *e = std::move(*capDeref);
                } else {
                    *e = std::move(*fieldAccess);
                }
                return;
            }
        }

        switch (e->kind) {
            case Expr::Kind::Unary:
            case Expr::Kind::Move:
                self(self, e->unary.expr.get());
                break;
            case Expr::Kind::Try:
                self(self, e->try_expr.expr.get());
                break;
            case Expr::Kind::Group:
                self(self, e->group.expr.get());
                break;
            case Expr::Kind::Cast:
                self(self, e->cast.base.get());
                break;
            case Expr::Kind::Binary:
                self(self, e->binary.lhs.get());
                self(self, e->binary.rhs.get());
                break;
            case Expr::Kind::Assign:
                self(self, e->assign.lhs.get());
                self(self, e->assign.rhs.get());
                break;
            case Expr::Kind::Ternary:
                self(self, e->ternary.cond.get());
                self(self, e->ternary.then_expr.get());
                self(self, e->ternary.else_expr.get());
                break;
            case Expr::Kind::Postfix:
                self(self, e->postfix.base.get());
                for (auto& op : e->postfix.ops) {
                    if (op.index) self(self, op.index.get());
                    for (auto& a : op.args) self(self, a.get());
                }
                break;
            case Expr::Kind::New:
                for (auto& a : e->new_expr.args) self(self, a.get());
                for (auto& d : e->new_expr.array_dims) self(self, d.get());
                break;
            case Expr::Kind::StructInit:
                for (auto& f : e->struct_init.fields) self(self, f.second.get());
                break;
            case Expr::Kind::ArrayLiteral:
                for (auto& item : e->array_items) self(self, item.get());
                break;
            case Expr::Kind::Intrinsic:
                for (auto& a : e->intrinsic.args) self(self, a.get());
                break;
            default:
                break;
        }
    };

    switch (stmt->kind) {
        case Stmt::Kind::ExprStmt:
            rewriteExpr(rewriteExpr, stmt->expr_stmt.get());
            break;
        case Stmt::Kind::Return:
            rewriteExpr(rewriteExpr, stmt->return_values.get());
            break;
        case Stmt::Kind::ThrowStmt:
            rewriteExpr(rewriteExpr, stmt->throw_stmt.expr.get());
            break;
        case Stmt::Kind::VarDecl:
            for (auto& it : stmt->var_decl.items) {
                if (it.init) rewriteExpr(rewriteExpr, it.init.get());
                for (auto& a : it.args) rewriteExpr(rewriteExpr, a.get());
            }
            break;
        case Stmt::Kind::Block:
            for (auto& s : stmt->block.stmts) {
                rewriteCapturesInStmt(s.get(), thisParamName, captureByRef);
            }
            break;
        case Stmt::Kind::If:
            if (stmt->if_stmt.cond) rewriteExpr(rewriteExpr, stmt->if_stmt.cond.get());
            if (stmt->if_stmt.then_block) rewriteCapturesInStmt(stmt->if_stmt.then_block.get(), thisParamName, captureByRef);
            for (auto& elif : stmt->if_stmt.elifs) {
                if (elif.cond) rewriteExpr(rewriteExpr, elif.cond.get());
                if (elif.block) rewriteCapturesInStmt(elif.block.get(), thisParamName, captureByRef);
            }
            if (stmt->if_stmt.else_block) rewriteCapturesInStmt(stmt->if_stmt.else_block.get(), thisParamName, captureByRef);
            break;
        case Stmt::Kind::While:
            if (stmt->while_stmt.cond) rewriteExpr(rewriteExpr, stmt->while_stmt.cond.get());
            if (stmt->while_stmt.body) rewriteCapturesInStmt(stmt->while_stmt.body.get(), thisParamName, captureByRef);
            break;
        case Stmt::Kind::ForIn:
            if (stmt->for_in_stmt.iterable) rewriteExpr(rewriteExpr, stmt->for_in_stmt.iterable.get());
            if (stmt->for_in_stmt.where_cond) rewriteExpr(rewriteExpr, stmt->for_in_stmt.where_cond.get());
            if (stmt->for_in_stmt.body) rewriteCapturesInStmt(stmt->for_in_stmt.body.get(), thisParamName, captureByRef);
            break;
        case Stmt::Kind::DoStmt:
            if (stmt->do_stmt.body) rewriteCapturesInStmt(stmt->do_stmt.body.get(), thisParamName, captureByRef);
            if (stmt->do_stmt.cond) rewriteExpr(rewriteExpr, stmt->do_stmt.cond.get());
            if (stmt->do_stmt.catch_body) rewriteCapturesInStmt(stmt->do_stmt.catch_body.get(), thisParamName, captureByRef);
            break;
        case Stmt::Kind::SwitchCase:
            if (stmt->switch_stmt.expr) rewriteExpr(rewriteExpr, stmt->switch_stmt.expr.get());
            for (auto& c : stmt->switch_stmt.cases) {
                for (auto& v : c.values) rewriteExpr(rewriteExpr, v.get());
                if (c.body) rewriteCapturesInStmt(c.body.get(), thisParamName, captureByRef);
            }
            break;
        case Stmt::Kind::Unsafe:
            if (stmt->unsafe_stmt.stmt) rewriteCapturesInStmt(stmt->unsafe_stmt.stmt.get(), thisParamName, captureByRef);
            break;
        case Stmt::Kind::Drop:
            rewriteExpr(rewriteExpr, stmt->drop_stmt.expr.get());
            break;
        case Stmt::Kind::Wipe:
            rewriteExpr(rewriteExpr, stmt->wipe_stmt.expr.get());
            break;
        default:
            break;
    }
}

std::unique_ptr<Expr> OopAndInterfacePhase::lowerLambdaExpr(
    Expr* expr,
    Function* currentFunc,
    std::vector<std::unique_ptr<Stmt>>& prefixStmts
) {
    if (!expr || expr->kind != Expr::Kind::Lambda) return nullptr;

    int id = lambda_counter_++;
    std::string lambdaStructName = "__lambda_" + std::to_string(id);
    std::string callFnName = lambdaStructName + "_call";
    std::string instVarName = "__lambda_inst_" + std::to_string(id);
    const std::string thisParamName = "this";
    bool hasCaptures = !expr->lambda.captures.empty();

    std::unordered_map<std::string, bool> captureByRef;

    if (hasCaptures) {
        auto clsStruct = std::make_unique<StructDef>();
        clsStruct->visibility = Visibility::Public;
        clsStruct->name = std::make_unique<QualifiedName>();
        clsStruct->name->parts = {lambdaStructName};

        std::vector<LoweringContext::StructFieldMeta> fieldMeta;

        for (const auto& cap : expr->lambda.captures) {
            captureByRef[cap.name] = cap.by_ref;

            std::unique_ptr<Type> fieldType;
            std::string irType = "i32";

            if (currentFunc) {
                for (const auto& p : currentFunc->params) {
                    if (p.name == cap.name && p.type) {
                        fieldType = ctx_.cloneType(p.type.get());
                        break;
                    }
                }
            }
            if (!fieldType && ctx_.var_struct_types_.count(cap.name)) {
                fieldType = ctx_.makeNamedValueType(ctx_.var_struct_types_.at(cap.name));
                irType = "ptr";
            }
            if (!fieldType && currentFunc && currentFunc->body) {
                auto findLocalVarType = [&](auto& self, Stmt* s) -> std::unique_ptr<Type> {
                    if (!s) return nullptr;
        if (s->kind == Stmt::Kind::VarDecl) {
            for (const auto& vitem : s->var_decl.items) {
                if (vitem.name == cap.name && s->var_decl.type) {
                    return ctx_.cloneType(s->var_decl.type.get());
                }
            }
        } else if (s->kind == Stmt::Kind::Block) {
            for (auto& sub : s->block.stmts) {
                if (auto found = self(self, sub.get())) return found;
            }
        } else if (s->kind == Stmt::Kind::If) {
            if (auto found = self(self, s->if_stmt.then_block.get())) return found;
            for (auto& el : s->if_stmt.elifs) {
                if (auto found = self(self, el.block.get())) return found;
            }
            if (auto found = self(self, s->if_stmt.else_block.get())) return found;
        } else if (s->kind == Stmt::Kind::While) {
            if (auto found = self(self, s->while_stmt.body.get())) return found;
        }
        return nullptr;
    };
    fieldType = findLocalVarType(findLocalVarType, currentFunc->body.get());
            }
            if (!fieldType) {
                fieldType = ctx_.makeNamedValueType("int");
            }
            bool hasPointerMod = !fieldType->modifiers.empty();
            if (cap.by_ref) {
                TypeModifier ptrMod;
                ptrMod.kind = TypeModifier::Kind::Pointer;
                fieldType->modifiers.push_back(std::move(ptrMod));
                irType = "ptr";
            } else if (hasPointerMod) {
                irType = "ptr";
            } else if (fieldType->base && !fieldType->base->parts.empty()) {
                const std::string& b = fieldType->base->parts.back();
                if (b == "bool") irType = "i1";
                else if (b == "char") irType = "i8";
                else if (b == "short") irType = "i16";
                else if (b == "long") irType = "i64";
                else if (b == "float") irType = "f32";
                else if (b == "double") irType = "f64";
                else if (b == "int") irType = "i32";
                else irType = "ptr";
            }

            VarDecl fvd;
            fvd.visibility = Visibility::Public;
            fvd.type = std::move(fieldType);
            VarDecl::Item item;
            item.name = cap.name;
            fvd.items.push_back(std::move(item));
            clsStruct->members.push_back(std::make_unique<VarDecl>(std::move(fvd)));

            fieldMeta.push_back({cap.name, irType, cap.by_ref, 1});
        }

        ctx_.struct_fields_[lambdaStructName] = std::move(fieldMeta);
        pending_decls_.push_back(std::move(clsStruct));

        // Deklarasi instance struct closure di scope pemanggil: __lambda_k __lambda_inst_k;
        VarDecl instDecl;
        instDecl.visibility = Visibility::Private;
        instDecl.type = ctx_.makeNamedValueType(lambdaStructName);
        VarDecl::Item instItem;
        instItem.name = instVarName;
        instDecl.items.push_back(std::move(instItem));

        auto stInstDecl = std::make_unique<Stmt>();
        stInstDecl->kind = Stmt::Kind::VarDecl;
        stInstDecl->var_decl = std::move(instDecl);
        prefixStmts.push_back(std::move(stInstDecl));

        // Isi tiap field capture pada __lambda_inst_k
        for (const auto& cap : expr->lambda.captures) {
            auto lhsField = std::make_unique<Expr>();
            lhsField->kind = Expr::Kind::Postfix;
            lhsField->postfix.base = ctx_.makeIdentExpr(instVarName, false);
            Expr::PostfixOp memOp;
            memOp.kind = Expr::PostfixOp::Kind::MemberAccess;
            memOp.name = cap.name;
            lhsField->postfix.ops.push_back(std::move(memOp));

            std::unique_ptr<Expr> rhsVal = ctx_.makeIdentExpr(cap.name, false);
            if (cap.by_ref) {
                auto refE = std::make_unique<Expr>();
                refE->kind = Expr::Kind::Unary;
                refE->unary.op = UnaryOp::Ref;
                refE->unary.expr = std::move(rhsVal);
                rhsVal = std::move(refE);
            }

            auto assignField = std::make_unique<Expr>();
            assignField->kind = Expr::Kind::Assign;
            assignField->assign.op = AssignOp::Assign;
            assignField->assign.lhs = std::move(lhsField);
            assignField->assign.rhs = std::move(rhsVal);

            auto stAssign = std::make_unique<Stmt>();
            stAssign->kind = Stmt::Kind::ExprStmt;
            stAssign->expr_stmt = std::move(assignField);
            prefixStmts.push_back(std::move(stAssign));
        }
    }

    // Bangun fungsi invoker ala C++: __lambda_k_call(__lambda_k* this, ...)
    auto callFn = std::make_unique<Function>();
    callFn->file = expr->file;
    callFn->line_start = expr->line_start;
    callFn->column_start = expr->column_start;
    callFn->visibility = Visibility::Public;

    callFn->name = std::make_unique<QualifiedName>();
    callFn->name->parts = {callFnName};
    callFn->name->is_absolute = false;

    if (expr->lambda.return_type) {
        callFn->return_types = ctx_.cloneType(expr->lambda.return_type.get());
    } else {
        callFn->return_types = ctx_.makeNamedValueType("void");
    }

    callFn->is_throws = expr->lambda.is_throws;
    if (expr->lambda.throws_type) {
        callFn->throws_type = ctx_.cloneType(expr->lambda.throws_type.get());
    }

    if (hasCaptures) {
        Function::Param thisParam;
        thisParam.type = ctx_.makeStructPointerType(lambdaStructName);
        thisParam.name = thisParamName;
        callFn->params.push_back(std::move(thisParam));
    }

    for (auto& p : expr->lambda.params) {
        Function::Param fp;
        fp.type = ctx_.cloneType(p.type.get());
        fp.name = p.name;
        fp.init = ctx_.cloneExpr(p.init.get());
        callFn->params.push_back(std::move(fp));
    }

    if (expr->lambda.body) {
        callFn->body = std::move(expr->lambda.body);
        if (hasCaptures) {
            rewriteCapturesInStmt(callFn->body.get(), thisParamName, captureByRef);
        }
    } else {
        callFn->body = std::make_unique<Stmt>();
        callFn->body->kind = Stmt::Kind::Block;
    }

    pending_decls_.push_back(std::move(callFn));

    // Simpan target invoker & instance di `var_struct_types_` dengan key khusus bila ada capture
    if (hasCaptures) {
        ctx_.var_struct_types_["__lambda_last_target"] = callFnName + "|" + instVarName;
    }

    // Jika punya capture, hasilkan pointer ke instance struct closure (&__lambda_inst_k);
    // jika tanpa capture, hasilkan pointer ke fungsi invoker (&__lambda_k_call).
    auto resRef = std::make_unique<Expr>();
    resRef->kind = Expr::Kind::Unary;
    resRef->unary.op = UnaryOp::Ref;
    resRef->unary.expr = ctx_.makeIdentExpr(hasCaptures ? instVarName : callFnName, false);
    return resRef;
}

std::unique_ptr<Function> OopAndInterfacePhase::lowerDestructorToFunction(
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
    thisParam.type = ctx_.makeStructPointerType(mangledStructName);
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

void OopAndInterfacePhase::prepareStructMethod(Function* mfn, const std::string& mangledStructName) {
    if (!mfn || !mfn->name || mfn->name->parts.empty()) return;

    std::string mangledMethodName = mfn->name->parts.back();
    ctx_.recordFunctionInterfaceMetadata(mangledMethodName, mfn);

    if (!mfn->is_static) {
        bool hasThisAlready = !mfn->params.empty() && mfn->params[0].name == "this";
        if (!hasThisAlready) {
            Function::Param thisParam;
            thisParam.type = ctx_.makeStructPointerType(mangledStructName);
            thisParam.name = "this";
            thisParam.init = nullptr;
            mfn->params.insert(mfn->params.begin(), std::move(thisParam));
        }
    }
}

void OopAndInterfacePhase::emitInterfaceSupportDecls(
    const LoweringContext::InterfaceMeta& meta,
    std::vector<std::unique_ptr<Node>>& outDecls
) {
    if (!ctx_.emitted_iface_support_.insert(meta.name).second) return;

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

    addFieldToStruct(fatSt.get(), "data", ctx_.makePtrType());
    addFieldToStruct(fatSt.get(), "vtable", ctx_.makePtrType());
    ctx_.struct_fields_[meta.name + "__FatPtr"] = {
        {"data", "ptr", true, 1},
        {"vtable", "ptr", true, 1}
    };
    outDecls.push_back(std::move(fatSt));

    auto vtSt = std::make_unique<StructDef>();
    vtSt->visibility = Visibility::Public;
    vtSt->name = std::make_unique<QualifiedName>();
    vtSt->name->parts = {meta.name + "_VTable"};

    std::vector<LoweringContext::StructFieldMeta> vtFieldMeta;
    for (const auto& m : meta.methods) {
        addFieldToStruct(vtSt.get(), m.name, ctx_.makePtrType());
        vtFieldMeta.push_back({m.name, "ptr", true, 1});
    }
    ctx_.struct_fields_[meta.name + "_VTable"] = std::move(vtFieldMeta);
    outDecls.push_back(std::move(vtSt));
}

void OopAndInterfacePhase::emitStructVtableInstance(
    const std::string& mangledStructName,
    const std::string& ifaceName,
    std::vector<std::unique_ptr<Node>>& outDecls
) {
    auto it = ctx_.interfaces_.find(ifaceName);
    if (it == ctx_.interfaces_.end()) return;

    emitInterfaceSupportDecls(it->second, outDecls);

    auto initExpr = std::make_unique<Expr>();
    initExpr->kind = Expr::Kind::StructInit;
    initExpr->struct_init.type_name = ctx_.makeNamedValueType(ifaceName + "_VTable");

    for (const auto& m : it->second.methods) {
        auto fnAddr = std::make_unique<Expr>();
        fnAddr->kind = Expr::Kind::Unary;
        fnAddr->unary.op = UnaryOp::Ref;
        fnAddr->unary.expr = ctx_.makeIdentExpr(mangledStructName + "_" + m.name, false);

        initExpr->struct_init.fields.push_back({m.name, std::move(fnAddr)});
    }

    VarDecl vtVar;
    vtVar.visibility = Visibility::Public;
    vtVar.type = ctx_.makeNamedValueType(ifaceName + "_VTable");

    VarDecl::Item item;
    item.name = mangledStructName + "_" + ifaceName + "_vtable";
    item.init = std::move(initExpr);
    vtVar.items.push_back(std::move(item));

    outDecls.push_back(std::make_unique<VarDecl>(std::move(vtVar)));
}

void OopAndInterfacePhase::lowerArrowInPostfix(Expr* expr) {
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

bool OopAndInterfacePhase::tryLowerInterfaceAssign(Expr* assignExpr, std::vector<std::unique_ptr<Stmt>>& outStmts) {
    if (!assignExpr || assignExpr->kind != Expr::Kind::Assign || assignExpr->assign.op != AssignOp::Assign) {
        return false;
    }
    if (!assignExpr->assign.lhs || !assignExpr->assign.rhs) return false;

    bool lhsIsPtrToFatPtr = false;
    std::string ifaceName = ctx_.resolveInterfaceFromExpr(assignExpr->assign.lhs.get(), lhsIsPtrToFatPtr);
    if (ifaceName.empty()) return false;

    bool rhsIsPtrToFatPtr = false;
    std::string rhsIface = ctx_.resolveInterfaceFromExpr(assignExpr->assign.rhs.get(), rhsIsPtrToFatPtr);
    if (!rhsIface.empty() && rhsIface == ifaceName) {
        return false;
    }

    std::string rhsStruct = ctx_.inferExprStructType(assignExpr->assign.rhs.get());
    if (rhsStruct.empty()) {
        const Expr* e = assignExpr->assign.rhs.get();
        while (e && e->kind == Expr::Kind::Group && e->group.expr) {
            e = e->group.expr.get();
        }
        if (e && e->kind == Expr::Kind::Unary && e->unary.op == UnaryOp::Ref && e->unary.expr) {
            e = e->unary.expr.get();
        }
        if (e && e->kind == Expr::Kind::Ident && e->ident && !e->ident->parts.empty()) {
            const std::string& idName = e->ident->parts.back();
            if (ctx_.var_struct_types_.count(idName)) {
                rhsStruct = ctx_.var_struct_types_.at(idName);
            }
        }
    }
    if (rhsStruct.empty()) return false;

    std::string resolvedStruct = ctx_.resolveKnownStructName(rhsStruct);
    if (!resolvedStruct.empty()) rhsStruct = resolvedStruct;

    if (lhsIsPtrToFatPtr) {
        std::string tmpName = ctx_.nextIfaceTmpName("__iface_ptr_");
        auto tmpBlock = ctx_.buildFatPtrTempAndAssignStmts(
            tmpName,
            ifaceName,
            rhsStruct,
            ctx_.cloneExpr(assignExpr->assign.rhs.get())
        );
        for (auto& s : tmpBlock->block.stmts) {
            outStmts.push_back(std::move(s));
        }

        auto storePtrExpr = std::make_unique<Expr>();
        storePtrExpr->kind = Expr::Kind::Assign;
        storePtrExpr->assign.op = AssignOp::Assign;
        storePtrExpr->assign.lhs = ctx_.cloneExpr(assignExpr->assign.lhs.get());
        storePtrExpr->assign.rhs = ctx_.makeRefExpr(tmpName);

        auto stStore = std::make_unique<Stmt>();
        stStore->kind = Stmt::Kind::ExprStmt;
        stStore->expr_stmt = std::move(storePtrExpr);
        outStmts.push_back(std::move(stStore));
        return true;
    }

    std::unique_ptr<Expr> dataRhs = ctx_.cloneExpr(assignExpr->assign.rhs.get());
    if (!ctx_.isExprAlreadyPointer(dataRhs.get())) {
        auto refExpr = std::make_unique<Expr>();
        refExpr->kind = Expr::Kind::Unary;
        refExpr->unary.op = UnaryOp::Ref;
        refExpr->unary.expr = std::move(dataRhs);
        dataRhs = std::move(refExpr);
    }

    std::unique_ptr<Expr> baseTarget = ctx_.buildFatPtrValueExpr(
        ctx_.cloneExpr(assignExpr->assign.lhs.get()),
        false
    );

    auto setData = std::make_unique<Expr>();
    setData->kind = Expr::Kind::Assign;
    setData->assign.op = AssignOp::Assign;

    auto lhsData = std::make_unique<Expr>();
    lhsData->kind = Expr::Kind::Postfix;
    lhsData->postfix.base = ctx_.cloneExpr(baseTarget.get());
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
    vtRef->unary.expr = ctx_.makeIdentExpr(rhsStruct + "_" + ifaceName + "_vtable", true);

    setVtable->assign.lhs = std::move(lhsVt);
    setVtable->assign.rhs = std::move(vtRef);

    auto stVt = std::make_unique<Stmt>();
    stVt->kind = Stmt::Kind::ExprStmt;
    stVt->expr_stmt = std::move(setVtable);
    outStmts.push_back(std::move(stVt));

    return true;
}

bool OopAndInterfacePhase::tryLowerInterfaceMethodCall(Expr* postfixExpr) {
    if (!postfixExpr || postfixExpr->kind != Expr::Kind::Postfix || !postfixExpr->postfix.base) {
        return false;
    }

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

    std::unique_ptr<Expr> receiverExpr;
    if (memIdx == 0) {
        receiverExpr = ctx_.cloneExpr(postfixExpr->postfix.base.get());
    } else {
        auto sub = std::make_unique<Expr>();
        sub->kind = Expr::Kind::Postfix;
        sub->postfix.base = ctx_.cloneExpr(postfixExpr->postfix.base.get());
        for (size_t k = 0; k < memIdx; ++k) {
            Expr::PostfixOp copied;
            copied.kind = postfixExpr->postfix.ops[k].kind;
            copied.name = postfixExpr->postfix.ops[k].name;
            copied.index = ctx_.cloneExpr(postfixExpr->postfix.ops[k].index.get());
            for (auto& a : postfixExpr->postfix.ops[k].args) {
                copied.args.push_back(ctx_.cloneExpr(a.get()));
            }
            sub->postfix.ops.push_back(std::move(copied));
        }
        receiverExpr = std::move(sub);
    }

    bool isPtrToFatPtr = false;
    std::string ifaceName = ctx_.resolveInterfaceFromExpr(receiverExpr.get(), isPtrToFatPtr);
    if (ifaceName.empty()) return false;

    std::unique_ptr<Expr> fatPtrVal = ctx_.buildFatPtrValueExpr(std::move(receiverExpr), isPtrToFatPtr);
    const auto& memOp = postfixExpr->postfix.ops[memIdx];
    auto& callOp = postfixExpr->postfix.ops[callIdx];

    auto dataAccess = std::make_unique<Expr>();
    dataAccess->kind = Expr::Kind::Postfix;
    dataAccess->postfix.base = ctx_.cloneExpr(fatPtrVal.get());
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
    vtAccess->postfix.base = std::move(fatPtrVal);
    Expr::PostfixOp vtOp;
    vtOp.kind = Expr::PostfixOp::Kind::MemberAccess;
    vtOp.name = "vtable";
    vtAccess->postfix.ops.push_back(std::move(vtOp));

    auto vtCast = std::make_unique<Expr>();
    vtCast->kind = Expr::Kind::Cast;
    vtCast->cast.base = std::move(vtAccess);

    auto vtPtrType = ctx_.makeNamedValueType(ifaceName + "_VTable");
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

void OopAndInterfacePhase::collectAndLowerInterfaceCallArgs(Expr* expr, std::vector<std::unique_ptr<Stmt>>& prefixStmts) {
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
                    auto it = ctx_.func_param_ifaces_.find(fnName);
                    for (size_t i = 0; i < op.args.size(); ++i) {
                        collectAndLowerInterfaceCallArgs(op.args[i].get(), prefixStmts);
                        if (it == ctx_.func_param_ifaces_.end() || i >= it->second.size()) continue;

                        const auto& pInfo = it->second[i];
                        if (pInfo.ifaceName.empty()) continue;

                        bool argIsPtrToFatPtr = false;
                        std::string argIface = ctx_.resolveInterfaceFromExpr(op.args[i].get(), argIsPtrToFatPtr);
                        if (!argIface.empty() && argIface == pInfo.ifaceName) {
                            if (pInfo.isPtr && !argIsPtrToFatPtr && op.args[i]) {
                                auto refE = std::make_unique<Expr>();
                                refE->kind = Expr::Kind::Unary;
                                refE->unary.op = UnaryOp::Ref;
                                refE->unary.expr = std::move(op.args[i]);
                                op.args[i] = std::move(refE);
                            }
                            continue;
                        }

                        std::string argStruct = ctx_.inferExprStructType(op.args[i].get());
                        if (argStruct.empty() && op.args[i]) {
                            const Expr* e = op.args[i].get();
                            while (e && e->kind == Expr::Kind::Group && e->group.expr) {
                                e = e->group.expr.get();
                            }
                            if (e && e->kind == Expr::Kind::Unary && e->unary.op == UnaryOp::Ref && e->unary.expr) {
                                e = e->unary.expr.get();
                            }
                            if (e && e->kind == Expr::Kind::New && e->new_expr.type && !e->new_expr.type->parts.empty()) {
                                argStruct = e->new_expr.type->parts.back();
                            } else if (e && e->kind == Expr::Kind::Ident && e->ident && !e->ident->parts.empty()) {
                                const std::string& idName = e->ident->parts.back();
                                if (ctx_.var_struct_types_.count(idName)) {
                                    argStruct = ctx_.var_struct_types_.at(idName);
                                }
                            }
                        }

                        if (argStruct.empty() ||
                            argStruct == pInfo.ifaceName + "__FatPtr" ||
                            argStruct == pInfo.ifaceName + "_VTable") {
                            continue;
                        }

                        std::string resolvedSt = ctx_.resolveKnownStructName(argStruct);
                        if (!resolvedSt.empty()) argStruct = resolvedSt;

                        std::string tmpName = ctx_.nextIfaceTmpName();
                        auto tmpBlock = ctx_.buildFatPtrTempAndAssignStmts(
                            tmpName,
                            pInfo.ifaceName,
                            argStruct,
                            std::move(op.args[i])
                        );
                        for (auto& s : tmpBlock->block.stmts) {
                            prefixStmts.push_back(std::move(s));
                        }

                        op.args[i] = pInfo.isPtr
                            ? ctx_.makeRefExpr(tmpName)
                            : ctx_.makeIdentExpr(tmpName, false);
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

void OopAndInterfacePhase::lowerExpr(Expr* expr) {
    if (!expr) return;

    switch (expr->kind) {
        case Expr::Kind::Postfix: {
            lowerExpr(expr->postfix.base.get());
            for (auto& op : expr->postfix.ops) {
                for (auto& a : op.args) lowerExpr(a.get());
                if (op.index) lowerExpr(op.index.get());
            }

            lowerArrowInPostfix(expr);
            if (tryLowerInterfaceMethodCall(expr)) {
                break;
            }

            // Alihkan panggilan variabel lambda ber-capture: `hitung(4)` -> `__lambda_0_call(&__lambda_inst_0, 4)`
            if (expr->postfix.base &&
                expr->postfix.base->kind == Expr::Kind::Ident &&
                expr->postfix.base->ident &&
                expr->postfix.base->ident->parts.size() == 1 &&
                !expr->postfix.ops.empty() &&
                expr->postfix.ops[0].kind == Expr::PostfixOp::Kind::Call) {
                const std::string& calleeName = expr->postfix.base->ident->parts[0];
                std::string mapKey = "__lambda_var_" + calleeName;
                auto mapIt = ctx_.var_struct_types_.find(mapKey);
                if (mapIt != ctx_.var_struct_types_.end()) {
                    const std::string& encoded = mapIt->second;
                    auto sep = encoded.find('|');
                    if (sep != std::string::npos) {
                        std::string targetCallFn = encoded.substr(0, sep);
                        std::string targetInstVar = encoded.substr(sep + 1);
                        std::vector<std::unique_ptr<Expr>> newArgs;
                        newArgs.push_back(ctx_.makeRefExpr(targetInstVar));
                        for (auto& a : expr->postfix.ops[0].args) {
                            newArgs.push_back(std::move(a));
                        }
                        expr->postfix.ops[0].args = std::move(newArgs);
                        expr->postfix.base = ctx_.makeIdentExpr(targetCallFn, false);
                        break;
                    }
                }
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
                            receiverExpr = ctx_.cloneExpr(expr->postfix.base.get());
                        } else {
                            auto subPostfix = std::make_unique<Expr>();
                            subPostfix->kind = Expr::Kind::Postfix;
                            subPostfix->postfix.base = ctx_.cloneExpr(expr->postfix.base.get());
                            for (size_t k = 0; k < i; ++k) {
                                Expr::PostfixOp subOp;
                                subOp.kind = expr->postfix.ops[k].kind;
                                subOp.name = expr->postfix.ops[k].name;
                                subOp.index = ctx_.cloneExpr(expr->postfix.ops[k].index.get());
                                for (auto& a : expr->postfix.ops[k].args) {
                                    subOp.args.push_back(ctx_.cloneExpr(a.get()));
                                }
                                subPostfix->postfix.ops.push_back(std::move(subOp));
                            }
                            receiverExpr = std::move(subPostfix);
                        }

                        std::string structType = ctx_.inferExprStructType(receiverExpr.get());
                        if (structType.empty() && receiverExpr &&
                            receiverExpr->kind == Expr::Kind::Ident &&
                            receiverExpr->ident && !receiverExpr->ident->parts.empty()) {
                            const std::string& rName = receiverExpr->ident->parts.back();
                            if (ctx_.var_struct_types_.count(rName)) {
                                structType = ctx_.var_struct_types_.at(rName);
                            }
                        }
                        if (!structType.empty()) {
                            std::string resolvedSt = ctx_.resolveKnownStructName(structType);
                            if (!resolvedSt.empty()) structType = resolvedSt;
                        }

                        /*bool isKnownMethod = (!structType.empty() &&
                            ctx_.struct_methods_.count(structType) &&
                            ctx_.struct_methods_.at(structType).count(memOp.name));

                        if (!isKnownMethod && !structType.empty()) {
                            bool isField = false;
                            if (ctx_.struct_fields_.count(structType)) {
                                for (const auto& f : ctx_.struct_fields_.at(structType)) {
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
                        bool isKnownField = false;
                        if (!structType.empty() && ctx_.struct_fields_.count(structType)) {
                             for (const auto& f : ctx_.struct_fields_.at(structType)) {
                                 if (f.name == memOp.name) {
                                     isKnownField = true;
                                     break;
                                 }
                             }
                        }

                        if(isKnownField) continue;*/
                        bool isKnownMethod = (!structType.empty() &&
                            ctx_.struct_methods_.count(structType) &&
                            ctx_.struct_methods_.at(structType).count(memOp.name));

                        bool isKnownField = false;
                        if (!structType.empty() && ctx_.struct_fields_.count(structType)) {
                            for (const auto& f : ctx_.struct_fields_.at(structType)) {
                                if (f.name == memOp.name) {
                                    isKnownField = true;
                                    break;
                                }
                            }
                        }

                        if (!isKnownMethod) {
                            continue;
                        }

                        if (isKnownMethod) {
                            std::string mangledMethod = structType + "_" + memOp.name;
                            std::vector<std::unique_ptr<Expr>> newArgs;
                            newArgs.push_back(ctx_.makeReceiverPointerExpr(receiverExpr.get()));
                            for (auto& a : callOp.args) {
                                newArgs.push_back(std::move(a));
                            }
                            callOp.args = std::move(newArgs);

                            if (i == 0) {
                                expr->postfix.base = ctx_.makeIdentExpr(mangledMethod, false);
                                expr->postfix.ops.erase(expr->postfix.ops.begin());
                                break;
                            } else {
                                auto callPostfix = std::make_unique<Expr>();
                                callPostfix->kind = Expr::Kind::Postfix;
                                callPostfix->postfix.base = ctx_.makeIdentExpr(mangledMethod, false);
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
                if (!ctx_.isShadowedByLocal(calleeName)) {
                    std::string sName = ctx_.resolveKnownStructName(calleeName);
                    if (!sName.empty() && ctx_.struct_has_ctor_.count(sName)) {
                        expr->postfix.base->ident->parts = {sName + "_construct"};
                        expr->postfix.base->ident->is_absolute = false;
                    }
                }
            }
            break;
        }
        case Expr::Kind::Lambda: {
            std::vector<std::unique_ptr<Stmt>> unusedPrefix;
            if (auto lowered = lowerLambdaExpr(expr, nullptr, unusedPrefix)) {
                *expr = std::move(*lowered);
            }
            break;
        }
        case Expr::Kind::Unary:
        case Expr::Kind::Move:
            lowerExpr(expr->unary.expr.get());
            break;
        case Expr::Kind::Try:
            lowerExpr(expr->try_expr.expr.get());
            break;
        case Expr::Kind::Group:
            lowerExpr(expr->group.expr.get());
            break;
        case Expr::Kind::Cast:
            lowerExpr(expr->cast.base.get());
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
        case Expr::Kind::New:
            for (auto& a : expr->new_expr.args) lowerExpr(a.get());
            for (auto& d : expr->new_expr.array_dims) lowerExpr(d.get());
            break;
        case Expr::Kind::StructInit:
            for (auto& f : expr->struct_init.fields) lowerExpr(f.second.get());
            break;
        case Expr::Kind::ArrayLiteral:
            for (auto& item : expr->array_items) lowerExpr(item.get());
            break;
        case Expr::Kind::Intrinsic:
            for (auto& a : expr->intrinsic.args) lowerExpr(a.get());
            break;
        default:
            break;
    }
}

void OopAndInterfacePhase::lowerStmt(Stmt* stmt, Function* currentFunc) {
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
            std::vector<std::unique_ptr<Stmt>> prefix;
            collectAndLowerDirectConstructors(stmt->expr_stmt, prefix);
            if (stmt->expr_stmt && stmt->expr_stmt->kind == Expr::Kind::Lambda) {
                if (auto lowered = lowerLambdaExpr(stmt->expr_stmt.get(), currentFunc, prefix)) {
                    stmt->expr_stmt = std::move(lowered);
                }
            } else {
                lowerExpr(stmt->expr_stmt.get());
            }
            collectAndLowerInterfaceCallArgs(stmt->expr_stmt.get(), prefix);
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
            std::vector<std::unique_ptr<Stmt>> prefix;
            collectAndLowerDirectConstructors(stmt->return_values, prefix);
            lowerExpr(stmt->return_values.get());
            collectAndLowerInterfaceCallArgs(stmt->return_values.get(), prefix);

            std::string fnName = (currentFunc && currentFunc->name && !currentFunc->name->parts.empty())
                ? currentFunc->name->parts.back() : "";
            auto retIt = ctx_.func_return_iface_types_.find(fnName);
            if (stmt->return_values && retIt != ctx_.func_return_iface_types_.end() && !retIt->second.ifaceName.empty()) {
                const auto& rInfo = retIt->second;
                std::string retStruct = ctx_.inferExprStructType(stmt->return_values.get());
                if (!retStruct.empty() &&
                    retStruct != rInfo.ifaceName + "__FatPtr" &&
                    retStruct != rInfo.ifaceName + "_VTable") {
                    std::string resolvedSt = ctx_.resolveKnownStructName(retStruct);
                    if (!resolvedSt.empty()) retStruct = resolvedSt;

                    std::string tmpName = ctx_.nextIfaceTmpName("__iface_ret_");
                    auto tmpBlock = ctx_.buildFatPtrTempAndAssignStmts(
                        tmpName,
                        rInfo.ifaceName,
                        retStruct,
                        std::move(stmt->return_values)
                    );
                    for (auto& s : tmpBlock->block.stmts) {
                        prefix.push_back(std::move(s));
                    }
                    stmt->return_values = rInfo.isPtr
                        ? ctx_.makeRefExpr(tmpName)
                        : ctx_.makeIdentExpr(tmpName, false);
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
        case Stmt::Kind::VarDecl: {
            ctx_.recordVarStructType("", stmt->var_decl.type.get());
            std::vector<std::unique_ptr<Stmt>> prefix;
            std::vector<std::unique_ptr<Stmt>> suffixCtorCalls;
            for (auto& it : stmt->var_decl.items) {
                ctx_.recordVarStructType(it.name, stmt->var_decl.type.get());
                if (isPlainStructValueDecl(stmt->var_decl.type.get(), it)) {
                    const std::string& typeName = stmt->var_decl.type->base->parts.back();
                    if (hasZeroArgConstructor(typeName)) {
                        suffixCtorCalls.push_back(
                            buildDefaultCtorCallStmt(typeName, ctx_.makeRefExpr(it.name))
                        );
                    }
                }

                if (it.init) {
                    std::vector<std::unique_ptr<Stmt>> assignInitStmts;
                    auto syntheticAssign = std::make_unique<Expr>();
                    syntheticAssign->kind = Expr::Kind::Assign;
                    syntheticAssign->assign.op = AssignOp::Assign;
                    syntheticAssign->assign.lhs = ctx_.makeIdentExpr(it.name, false);
                    syntheticAssign->assign.rhs = ctx_.cloneExpr(it.init.get());
                    if (tryLowerInterfaceAssign(syntheticAssign.get(), assignInitStmts)) {
                        for (auto& s : assignInitStmts) {
                            suffixCtorCalls.push_back(std::move(s));
                        }
                        it.init.reset();
                    }
                }
                if (it.init) {
                    if (it.init->kind == Expr::Kind::Lambda) {
                        ctx_.var_struct_types_.erase("__lambda_last_target");
                        if (auto loweredLambda = lowerLambdaExpr(it.init.get(), currentFunc, prefix)) {
                            it.init = std::move(loweredLambda);
                            auto lastIt = ctx_.var_struct_types_.find("__lambda_last_target");
                            if (lastIt != ctx_.var_struct_types_.end()) {
                                ctx_.var_struct_types_["__lambda_var_" + it.name] = lastIt->second;
                                ctx_.var_struct_types_.erase(lastIt);
                            }
                        }
                    } else {
                        lowerExpr(it.init.get());
                    }
                    collectAndLowerInterfaceCallArgs(it.init.get(), prefix);
                    ctx_.lowerConstructorCallInInit(it.name, it.init.get());

                    std::string ctorStruct;
                    if (ctx_.isConstructCallExpr(it.init.get(), ctorStruct)) {
                        auto callStmt = std::make_unique<Stmt>();
                        callStmt->kind = Stmt::Kind::ExprStmt;
                        callStmt->expr_stmt = std::move(it.init);
                        suffixCtorCalls.push_back(std::move(callStmt));
                    }
                }
                for (auto& a : it.args) {
                    if (a) {
                        collectAndLowerDirectConstructors(a, prefix);
                        lowerExpr(a.get());
                        collectAndLowerInterfaceCallArgs(a.get(), prefix);
                    }
                }
            }
            if (!prefix.empty() || !suffixCtorCalls.empty()) {
                auto blk = std::make_unique<Stmt>();
                blk->kind = Stmt::Kind::Block;
                for (auto& p : prefix) blk->block.stmts.push_back(std::move(p));
                auto declStmt = std::make_unique<Stmt>();
                declStmt->kind = Stmt::Kind::VarDecl;
                declStmt->var_decl = std::move(stmt->var_decl);
                blk->block.stmts.push_back(std::move(declStmt));
                for (auto& cStmt : suffixCtorCalls) blk->block.stmts.push_back(std::move(cStmt));
                *stmt = std::move(*blk);
            }
            break;
        }
        case Stmt::Kind::Block:
            for (auto& s : stmt->block.stmts) lowerStmt(s.get(), currentFunc);
            break;
        case Stmt::Kind::If:
            if (stmt->if_stmt.cond) lowerExpr(stmt->if_stmt.cond.get());
            if (stmt->if_stmt.then_block) lowerStmt(stmt->if_stmt.then_block.get(), currentFunc);
            for (auto& elif : stmt->if_stmt.elifs) {
                if (elif.cond) lowerExpr(elif.cond.get());
                if (elif.block) lowerStmt(elif.block.get(), currentFunc);
            }
            if (stmt->if_stmt.else_block) lowerStmt(stmt->if_stmt.else_block.get(), currentFunc);
            break;
        case Stmt::Kind::While:
            if (stmt->while_stmt.cond) lowerExpr(stmt->while_stmt.cond.get());
            if (stmt->while_stmt.body) lowerStmt(stmt->while_stmt.body.get(), currentFunc);
            break;
        case Stmt::Kind::ForIn:
            if (stmt->for_in_stmt.iterable) lowerExpr(stmt->for_in_stmt.iterable.get());
            if (stmt->for_in_stmt.where_cond) lowerExpr(stmt->for_in_stmt.where_cond.get());
            if (stmt->for_in_stmt.body) lowerStmt(stmt->for_in_stmt.body.get(), currentFunc);
            break;
        case Stmt::Kind::DoStmt:
            if (stmt->do_stmt.body) lowerStmt(stmt->do_stmt.body.get(), currentFunc);
            if (stmt->do_stmt.cond) lowerExpr(stmt->do_stmt.cond.get());
            if (stmt->do_stmt.catch_body) lowerStmt(stmt->do_stmt.catch_body.get(), currentFunc);
            break;
        case Stmt::Kind::SwitchCase:
            if (stmt->switch_stmt.expr) lowerExpr(stmt->switch_stmt.expr.get());
            for (auto& c : stmt->switch_stmt.cases) {
                for (auto& v : c.values) lowerExpr(v.get());
                if (c.body) lowerStmt(c.body.get(), currentFunc);
            }
            break;
        case Stmt::Kind::Unsafe:
            if (stmt->unsafe_stmt.stmt) lowerStmt(stmt->unsafe_stmt.stmt.get(), currentFunc);
            break;
        case Stmt::Kind::Drop:
            lowerExpr(stmt->drop_stmt.expr.get());
            break;
        case Stmt::Kind::Wipe:
            lowerExpr(stmt->wipe_stmt.expr.get());
            break;
        case Stmt::Kind::ArrayStream: {
            std::vector<std::unique_ptr<Stmt>> prefix;
            if (stmt->array_stream.target) {
                lowerExpr(stmt->array_stream.target.get());
                collectAndLowerInterfaceCallArgs(stmt->array_stream.target.get(), prefix);
            }
            for (auto& src : stmt->array_stream.sources) {
                if (src) {
                    lowerExpr(src.get());
                    collectAndLowerInterfaceCallArgs(src.get(), prefix);
                }
            }
            if (!prefix.empty()) {
                auto blk = std::make_unique<Stmt>();
                blk->kind = Stmt::Kind::Block;
                for (auto& p : prefix) blk->block.stmts.push_back(std::move(p));
                auto streamStmt = std::make_unique<Stmt>();
                streamStmt->kind = Stmt::Kind::ArrayStream;
                streamStmt->array_stream = std::move(stmt->array_stream);
                blk->block.stmts.push_back(std::move(streamStmt));
                *stmt = std::move(*blk);
            }
            break;
        }
        case Stmt::Kind::ThrowStmt:
            lowerExpr(stmt->throw_stmt.expr.get());
            break;
        default:
            break;
    }
}

void OopAndInterfacePhase::lowerFunction(Function* func) {
    if (!func) return;

    if (func->name && !func->name->parts.empty()) {
        ctx_.recordFunctionInterfaceMetadata(func->name->parts.back(), func);
    }

    for (const auto& p : func->params) {
        ctx_.recordVarStructType(p.name, p.type.get());
    }
    std::vector<std::unique_ptr<Stmt>> paramPrefix;
    lowerParamDefaultInits(func->params, paramPrefix);

    if (func->body) {
        if (!paramPrefix.empty() && func->body->kind == Stmt::Kind::Block) {
            auto& stmts = func->body->block.stmts;
            stmts.insert(
                stmts.begin(),
                std::make_move_iterator(paramPrefix.begin()),
                std::make_move_iterator(paramPrefix.end())
            );
        }
        lowerStmt(func->body.get(), func);
    }
}

void OopAndInterfacePhase::run(FileProgram* program) {
    if (!program) return;

    std::vector<std::unique_ptr<Node>> nextDecls;
    for (auto& node : program->decls) {
        if (auto st = dynamic_cast<StructDef*>(node.get())) {
            std::string mangledStructName = (st->name && !st->name->parts.empty())
                ? st->name->parts.back() : "AnonymousStruct";

            auto parentIt = ctx_.struct_parent_iface_.find(mangledStructName);
            if (parentIt != ctx_.struct_parent_iface_.end()) {
                emitStructVtableInstance(mangledStructName, parentIt->second, nextDecls);
            }

            std::vector<std::unique_ptr<Node>> remainingMembers;
            for (auto& mem : st->members) {
                if (auto mfn = dynamic_cast<Function*>(mem.get())) {
                    prepareStructMethod(mfn, mangledStructName);
                    nextDecls.push_back(std::move(mem));
                } else {
                    remainingMembers.push_back(std::move(mem));
                }
            }
            st->members = std::move(remainingMembers);

            if (st->ctor) {
                ctx_.struct_has_ctor_[mangledStructName] = true;
                if (auto ctorFn = lowerConstructorToFunction(st->ctor.get(), mangledStructName)) {
                    nextDecls.push_back(std::move(ctorFn));
                }
            }
            if (st->dtor) {
                ctx_.struct_has_dtor_[mangledStructName] = true;
                if (auto dtorFn = lowerDestructorToFunction(st->dtor.get(), mangledStructName)) {
                    nextDecls.push_back(std::move(dtorFn));
                }
            }
            if (st->default_ctor) {
                if (auto defCtorFn = lowerConstructorToFunction(st->default_ctor.get(), mangledStructName)) {
                    injectFieldDefaultConstructors(defCtorFn.get(), st, mangledStructName);
                    nextDecls.push_back(std::move(defCtorFn));
                }
            }
        }
        nextDecls.push_back(std::move(node));
    }
    program->decls = std::move(nextDecls);

    for (auto& node : program->decls) {
        if (auto func = dynamic_cast<Function*>(node.get())) {
            if (func->name && !func->name->parts.empty()) {
                ctx_.recordFunctionInterfaceMetadata(func->name->parts.back(), func);
            }
        }
    }

    for (auto& node : program->decls) {
        if (auto func = dynamic_cast<Function*>(node.get())) {
            lowerFunction(func);
        }
    }
    for (auto& d : pending_decls_) {
        program->decls.push_back(std::move(d));
    }
    pending_decls_.clear();
}
