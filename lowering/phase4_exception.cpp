#include "phase4_exception.hpp"

namespace {

bool isThrowingFuncPtrType(const Type* t) {
    if (!t) return false;
    for (const auto& mod : t->modifiers) {
        if (mod.kind == TypeModifier::Kind::FuncPtr && mod.throws_type != nullptr) {
            return true;
        }
        if (mod.func_return && isThrowingFuncPtrType(mod.func_return.get())) {
            return true;
        }
    }
    return false;
}

std::string buildPostfixChainKey(const Expr* postfixExpr, size_t opLimit) {
    if (!postfixExpr || postfixExpr->kind != Expr::Kind::Postfix) return "";
    if (!postfixExpr->postfix.base ||
        postfixExpr->postfix.base->kind != Expr::Kind::Ident ||
        !postfixExpr->postfix.base->ident ||
        postfixExpr->postfix.base->ident->parts.empty()) {
        return "";
    }

    std::string key = postfixExpr->postfix.base->ident->parts.back();
    for (size_t k = 0; k < opLimit && k < postfixExpr->postfix.ops.size(); ++k) {
        const auto& step = postfixExpr->postfix.ops[k];
        if (!step.name.empty()) {
            key += "." + step.name;
        }
    }
    return key;
}

} // namespace

bool ExceptionPhase::endsWithReturnStmt(const Stmt* s) const {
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

void ExceptionPhase::injectErrSlotInExpr(Expr* expr, const std::string& slotName) {
    if (!expr) return;

    switch (expr->kind) {
        case Expr::Kind::Postfix: {
            injectErrSlotInExpr(expr->postfix.base.get(), slotName);

            for (auto& op : expr->postfix.ops) {
                for (auto& arg : op.args) {
                    injectErrSlotInExpr(arg.get(), slotName);
                }
                if (op.index) {
                    injectErrSlotInExpr(op.index.get(), slotName);
                }
                if (op.kind == Expr::PostfixOp::Kind::Call) {
                    op.args.push_back(ctx_.makeRefExpr(slotName));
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


/*void ExceptionPhase::injectErrSlotInExpr(Expr* expr, const std::string& slotName) {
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
                        const std::string& baseName = expr->postfix.base->ident->parts.back();
                        isThrowingCall = ctx_.throwing_functions.count(baseName) > 0;
                        if (!isThrowingCall) {
                            auto fpIt = ctx_.funcptr_types_.find(baseName);
                            if (fpIt != ctx_.funcptr_types_.end()) {
                                isThrowingCall = isThrowingFuncPtrType(fpIt->second);
                            }
                        }
                    } else if (i > 0) {
                        const auto& prev = expr->postfix.ops[i - 1];
                        if (!prev.name.empty()) {
                            isThrowingCall = ctx_.throwing_functions.count(prev.name) > 0;
                        }
                        if (!isThrowingCall) {
                            std::string chainKey = buildPostfixChainKey(expr, i);
                            if (!chainKey.empty()) {
                                auto fpIt = ctx_.funcptr_types_.find(chainKey);
                                if (fpIt != ctx_.funcptr_types_.end()) {
                                    isThrowingCall = isThrowingFuncPtrType(fpIt->second);
                                }
                            }
                        }
                    }
                    if (isThrowingCall) {
                        op.args.push_back(ctx_.makeRefExpr(slotName));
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
}*/

bool ExceptionPhase::consumeTryAndInjectSlot(Expr* expr, const std::string& slotName) {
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

bool ExceptionPhase::tryHandleStmtInDo(Stmt* s, const std::string& slotName) {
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

void ExceptionPhase::lowerExpr(Expr* expr) {
    if (!expr) return;

    switch (expr->kind) {
        case Expr::Kind::Postfix: {
            lowerExpr(expr->postfix.base.get());

            bool isThrowingCall = false;
            if (expr->postfix.base &&
                expr->postfix.base->kind == Expr::Kind::Ident &&
                expr->postfix.base->ident &&
                !expr->postfix.base->ident->parts.empty()) {
                const std::string& baseName = expr->postfix.base->ident->parts.back();
                isThrowingCall = ctx_.throwing_functions.count(baseName) > 0;
                if (!isThrowingCall) {
                    auto fpIt = ctx_.funcptr_types_.find(baseName);
                    if (fpIt != ctx_.funcptr_types_.end()) {
                        isThrowingCall = isThrowingFuncPtrType(fpIt->second);
                    }
                }
            }

            for (size_t i = 0; i < expr->postfix.ops.size(); ++i) {
                auto& op = expr->postfix.ops[i];
                for (auto& arg : op.args) lowerExpr(arg.get());
                if (op.index) lowerExpr(op.index.get());
                if (op.kind == Expr::PostfixOp::Kind::Call) {
                    bool callThrows = isThrowingCall;
                    if (!callThrows && i > 0) {
                        std::string chainKey = buildPostfixChainKey(expr, i);
                        if (!chainKey.empty()) {
                            auto fpIt = ctx_.funcptr_types_.find(chainKey);
                            if (fpIt != ctx_.funcptr_types_.end()) {
                                callThrows = isThrowingFuncPtrType(fpIt->second);
                            }
                        }
                    }
                    if (callThrows) {
                        op.args.push_back(ctx_.makeNullLiteral());
                        isThrowingCall = false;
                    }
                }
            }
            break;
        }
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

void ExceptionPhase::lowerStmt(Stmt* stmt) {
    if (!stmt) return;

    switch (stmt->kind) {
        case Stmt::Kind::ExprStmt:
            lowerExpr(stmt->expr_stmt.get());
            break;
        case Stmt::Kind::Return:
            lowerExpr(stmt->return_values.get());
            break;
        case Stmt::Kind::VarDecl:
            for (auto& it : stmt->var_decl.items) {
                if (stmt->var_decl.type) {
                    for (const auto& mod : stmt->var_decl.type->modifiers) {
                        if (mod.kind == TypeModifier::Kind::FuncPtr) {
                            ctx_.funcptr_types_[it.name] = stmt->var_decl.type.get();
                            break;
                        }
                    }
                }
                lowerExpr(it.init.get());
                for (auto& a : it.args) lowerExpr(a.get());
            }
            break;
        case Stmt::Kind::Block:
            for (auto& s : stmt->block.stmts) lowerStmt(s.get());
            break;
        case Stmt::Kind::If:
            if (stmt->if_stmt.cond) lowerExpr(stmt->if_stmt.cond.get());
            if (stmt->if_stmt.then_block) lowerStmt(stmt->if_stmt.then_block.get());
            for (auto& elif : stmt->if_stmt.elifs) {
                if (elif.cond) lowerExpr(elif.cond.get());
                if (elif.block) lowerStmt(elif.block.get());
            }
            if (stmt->if_stmt.else_block) lowerStmt(stmt->if_stmt.else_block.get());
            break;
        case Stmt::Kind::While:
            if (stmt->while_stmt.cond) lowerExpr(stmt->while_stmt.cond.get());
            if (stmt->while_stmt.body) lowerStmt(stmt->while_stmt.body.get());
            break;
        case Stmt::Kind::DoStmt: {
            if (stmt->do_stmt.iscatch) {
                std::string slotName = "__err_slot_" + std::to_string(ctx_.err_var_counter++);
                std::string initVarName = slotName + "_init";
                std::string catchLabel = "__catch_" + std::to_string(ctx_.label_counter);
                std::string endLabel = "__do_end_" + std::to_string(ctx_.label_counter++);

                Type* errTypePtr = stmt->do_stmt.error_var.type.get();
                bool isPtrLike = ctx_.isPointerLikeType(errTypePtr);

                std::unique_ptr<Expr> rawInit;
                if (!stmt->do_stmt.error_var.items.empty() && stmt->do_stmt.error_var.items[0].init) {
                    rawInit = std::move(stmt->do_stmt.error_var.items[0].init);
                } else if (isPtrLike) {
                    rawInit = ctx_.makeNullLiteral();
                } else {
                    rawInit = ctx_.createDefaultReturnExpr(errTypePtr);
                }

                auto desugaredBlock = std::make_unique<Stmt>();
                desugaredBlock->kind = Stmt::Kind::Block;

                VarDecl initDecl;
                initDecl.type = ctx_.cloneType(errTypePtr);
                VarDecl::Item initItem;
                initItem.name = initVarName;
                initItem.init = std::move(rawInit);
                initDecl.items.push_back(std::move(initItem));

                auto initDeclStmt = std::make_unique<Stmt>();
                initDeclStmt->kind = Stmt::Kind::VarDecl;
                initDeclStmt->var_decl = std::move(initDecl);
                desugaredBlock->block.stmts.push_back(std::move(initDeclStmt));

                VarDecl slotDecl;
                slotDecl.type = ctx_.cloneType(errTypePtr);
                VarDecl::Item slotItem;
                slotItem.name = slotName;
                slotItem.init = ctx_.makeIdentExpr(initVarName);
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
                        condExpr->binary.lhs = ctx_.makeIdentExpr(slotName);
                        condExpr->binary.rhs = isPtrLike ? ctx_.makeNullLiteral() : ctx_.makeIdentExpr(initVarName);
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
                    stmt->do_stmt.error_var.items[0].init = ctx_.makeIdentExpr(slotName);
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
        case Stmt::Kind::SwitchCase:
            if (stmt->switch_stmt.expr) lowerExpr(stmt->switch_stmt.expr.get());
            for (auto& c : stmt->switch_stmt.cases) {
                for (auto& v : c.values) lowerExpr(v.get());
                if (c.body) lowerStmt(c.body.get());
            }
            break;
        case Stmt::Kind::Unsafe:
            if (stmt->unsafe_stmt.stmt) lowerStmt(stmt->unsafe_stmt.stmt.get());
            break;
        case Stmt::Kind::ThrowStmt: {
            auto assignExpr = std::make_unique<Expr>();
            assignExpr->kind = Expr::Kind::Assign;
            assignExpr->assign.op = AssignOp::Assign;

            auto lhsDeref = std::make_unique<Expr>();
            lhsDeref->kind = Expr::Kind::Unary;
            lhsDeref->unary.op = UnaryOp::Deref;
            lhsDeref->unary.expr = ctx_.makeIdentExpr("__throwed");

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
            condExpr->binary.lhs = ctx_.makeIdentExpr("__throwed");
            condExpr->binary.rhs = ctx_.makeNullLiteral();

            auto ifStmt = std::make_unique<Stmt>();
            ifStmt->kind = Stmt::Kind::If;
            ifStmt->if_stmt.cond = std::move(condExpr);
            ifStmt->if_stmt.then_block = std::move(thenBlock);

            auto returnStmt = std::make_unique<Stmt>();
            returnStmt->kind = Stmt::Kind::Return;
            returnStmt->return_values = ctx_.createDefaultReturnExpr(ctx_.current_return_type);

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

void ExceptionPhase::lowerFunction(Function* func) {
    if (!func) return;
    bool was_throws = func->is_throws && func->throws_type;

    for (const auto& p : func->params) {
        if (p.type) {
            for (const auto& mod : p.type->modifiers) {
                if (mod.kind == TypeModifier::Kind::FuncPtr) {
                    ctx_.funcptr_types_[p.name] = p.type.get();
                    break;
                }
            }
        }
    }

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

    ctx_.current_return_type = func->return_types.get();
    if (func->body) {
        lowerStmt(func->body.get());
    }
    ctx_.current_return_type = nullptr;

    if (was_throws) {
        func->is_throws = false;
        func->throws_type = nullptr;
    }
}

void ExceptionPhase::run(FileProgram* program) {
    if (!program) return;
    for (auto& node : program->decls) {
        if (auto func = dynamic_cast<Function*>(node.get())) {
            lowerFunction(func);
        }
    }
}
