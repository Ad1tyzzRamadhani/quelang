#include "phase0_decorators_and_wrappers.hpp"

namespace {

static std::unique_ptr<Type> cloneType0(const Type* src) {
    if (!src) return nullptr;
    auto out = std::make_unique<Type>();
    out->line_start = src->line_start;
    out->column_start = src->column_start;
    out->line_end = src->line_end;
    out->column_end = src->column_end;
    out->file = src->file;
    out->is_array = src->is_array;
    out->unsized_array = src->unsized_array;
    out->qualifiers = src->qualifiers;
    if (src->base) {
        out->base = std::make_unique<QualifiedName>();
        out->base->parts = src->base->parts;
        out->base->is_absolute = src->base->is_absolute;
    }
    for (const auto& m : src->modifiers) {
        TypeModifier cm;
        cm.kind = m.kind;
        for (const auto& fp : m.func_params) cm.func_params.push_back(cloneType0(fp.get()));
        cm.func_return = cloneType0(m.func_return.get());
        cm.throws_type = cloneType0(m.throws_type.get());
        out->modifiers.push_back(std::move(cm));
    }
    if (src->bit_width) {
        out->bit_width = std::make_unique<Literal>();
        out->bit_width->kind = src->bit_width->kind;
        out->bit_width->value = src->bit_width->value;
    }
    for (const auto& d : src->array_dims) {
        if (!d) continue;
        auto cd = std::make_unique<Literal>();
        cd->kind = d->kind;
        cd->value = d->value;
        out->array_dims.push_back(std::move(cd));
    }
    return out;
}

static std::unique_ptr<Expr> cloneExpr0(const Expr* src) {
    if (!src) return nullptr;
    auto out = std::make_unique<Expr>();
    out->kind = src->kind;
    out->line_start = src->line_start;
    out->column_start = src->column_start;
    out->line_end = src->line_end;
    out->column_end = src->column_end;
    out->file = src->file;
    if (src->literal) {
        out->literal = std::make_unique<Literal>();
        out->literal->kind = src->literal->kind;
        out->literal->value = src->literal->value;
    }
    if (src->ident) {
        out->ident = std::make_unique<QualifiedName>();
        out->ident->parts = src->ident->parts;
        out->ident->is_absolute = src->ident->is_absolute;
    }
    switch (src->kind) {
        case Expr::Kind::Unary:
        case Expr::Kind::Move:
            out->unary.op = src->unary.op;
            out->unary.expr = cloneExpr0(src->unary.expr.get());
            break;
        case Expr::Kind::Try:
            out->try_expr.expr = cloneExpr0(src->try_expr.expr.get());
            break;
        case Expr::Kind::Group:
            out->group.expr = cloneExpr0(src->group.expr.get());
            break;
        case Expr::Kind::Binary:
            out->binary.op = src->binary.op;
            out->binary.lhs = cloneExpr0(src->binary.lhs.get());
            out->binary.rhs = cloneExpr0(src->binary.rhs.get());
            break;
        case Expr::Kind::Assign:
            out->assign.op = src->assign.op;
            out->assign.lhs = cloneExpr0(src->assign.lhs.get());
            out->assign.rhs = cloneExpr0(src->assign.rhs.get());
            break;
        case Expr::Kind::Ternary:
            out->ternary.cond = cloneExpr0(src->ternary.cond.get());
            out->ternary.then_expr = cloneExpr0(src->ternary.then_expr.get());
            out->ternary.else_expr = cloneExpr0(src->ternary.else_expr.get());
            break;
        case Expr::Kind::Cast:
            out->cast.base = cloneExpr0(src->cast.base.get());
            out->cast.target = cloneType0(src->cast.target.get());
            break;
        case Expr::Kind::Postfix:
            out->postfix.base = cloneExpr0(src->postfix.base.get());
            for (const auto& op : src->postfix.ops) {
                Expr::PostfixOp cop;
                cop.kind = op.kind;
                cop.name = op.name;
                for (const auto& a : op.args) cop.args.push_back(cloneExpr0(a.get()));
                cop.index = cloneExpr0(op.index.get());
                out->postfix.ops.push_back(std::move(cop));
            }
            break;
        case Expr::Kind::StructInit:
            out->struct_init.type_name = cloneType0(src->struct_init.type_name.get());
            for (const auto& f : src->struct_init.fields) {
                out->struct_init.fields.emplace_back(f.first, cloneExpr0(f.second.get()));
            }
            break;
        case Expr::Kind::ArrayLiteral:
            for (const auto& item : src->array_items) out->array_items.push_back(cloneExpr0(item.get()));
            out->array_size = src->array_size;
            break;
        case Expr::Kind::Intrinsic:
            out->intrinsic.name = src->intrinsic.name;
            out->intrinsic.type = cloneType0(src->intrinsic.type.get());
            for (const auto& a : src->intrinsic.args) out->intrinsic.args.push_back(cloneExpr0(a.get()));
            break;
        default:
            break;
    }
    return out;
}

static std::unique_ptr<Expr> makeIdentExpr(const std::string& name) {
    auto e = std::make_unique<Expr>();
    e->kind = Expr::Kind::Ident;
    e->ident = std::make_unique<QualifiedName>();
    e->ident->parts = {name};
    return e;
}

static std::unique_ptr<Expr> makeAddrOfExpr(std::unique_ptr<Expr> inner) {
    auto e = std::make_unique<Expr>();
    e->kind = Expr::Kind::Unary;
    e->unary.op = UnaryOp::Ref;
    e->unary.expr = std::move(inner);
    return e;
}

static std::unique_ptr<Expr> makeCallExpr(
    std::unique_ptr<Expr> callee,
    std::vector<std::unique_ptr<Expr>> args) {
    auto e = std::make_unique<Expr>();
    e->kind = Expr::Kind::Postfix;
    e->postfix.base = std::move(callee);
    Expr::PostfixOp call_op;
    call_op.kind = Expr::PostfixOp::Kind::Call;
    call_op.args = std::move(args);
    e->postfix.ops.push_back(std::move(call_op));
    return e;
}

static std::string extractAnnotationName(const Annotation* ann) {
    if (!ann || !ann->expression) return "";
    if (ann->expression->kind == Expr::Kind::Ident &&
        ann->expression->ident &&
        !ann->expression->ident->parts.empty()) {
        return ann->expression->ident->parts.back();
    }
    if (ann->expression->kind == Expr::Kind::Postfix &&
        ann->expression->postfix.base &&
        ann->expression->postfix.base->kind == Expr::Kind::Ident &&
        ann->expression->postfix.base->ident &&
        !ann->expression->postfix.base->ident->parts.empty()) {
        return ann->expression->postfix.base->ident->parts.back();
    }
    return "";
}

} // namespace

void DecoratorAndWrapperPhase::collectWrappers(FileProgram* program) {
    global_wrappers_.clear();
    struct_wrappers_.clear();

    for (auto& node : program->decls) {
        if (auto fn = dynamic_cast<Function*>(node.get())) {
            if (fn->wrap.has_value() && fn->name && !fn->name->parts.empty()) {
                std::string wname = fn->name->parts.back();
                WrapperInfo info;
                info.name = wname;
                info.owner_struct = "";
                info.fn_node = fn;

                Function::Param wp;
                wp.type = std::move(fn->wrap->param_type);
                wp.name = std::move(fn->wrap->param_name);
                fn->params.insert(fn->params.begin(), std::move(wp));
                fn->wrap.reset();

                global_wrappers_[wname] = std::move(info);
            }
        } else if (auto st = dynamic_cast<StructDef*>(node.get())) {
            std::string st_name = (st->name && !st->name->parts.empty()) ? st->name->parts.back() : "";
            if (st_name.empty()) continue;
            for (auto& mem : st->members) {
                if (auto mfn = dynamic_cast<Function*>(mem.get())) {
                    if (mfn->wrap.has_value() && mfn->name && !mfn->name->parts.empty()) {
                        std::string wname = mfn->name->parts.back();
                        WrapperInfo info;
                        info.name = wname;
                        info.owner_struct = st_name;
                        info.fn_node = mfn;

                        Function::Param wp;
                        wp.type = std::move(mfn->wrap->param_type);
                        wp.name = std::move(mfn->wrap->param_name);
                        mfn->params.insert(mfn->params.begin(), std::move(wp));
                        mfn->wrap.reset();

                        struct_wrappers_[st_name][wname] = std::move(info);
                    }
                }
            }
        }
    }
}

void DecoratorAndWrapperPhase::transformFunction(
    Function* target,
    const std::string& owner_struct,
    std::vector<std::unique_ptr<Node>>& out_decls,
    std::vector<std::unique_ptr<Node>>& out_struct_members) {
    (void)owner_struct;
    (void)out_decls;
    (void)out_struct_members;
    if (!target || !target->name || target->name->parts.empty() || !target->annotation) {
        return;
    }

    std::string fn_name = target->name->parts.back();
    std::string dec_name = extractAnnotationName(target->annotation.get());
    if (!dec_name.empty()) {
        decorated_to_wrapper_[fn_name] = dec_name;
    }
    target->annotation.reset();
}

void DecoratorAndWrapperPhase::rewriteCallsInExpr(Expr* expr) {
    if (!expr) return;
    switch (expr->kind) {
        case Expr::Kind::Postfix: {
            for (auto& op : expr->postfix.ops) {
                for (auto& a : op.args) rewriteCallsInExpr(a.get());
                if (op.index) rewriteCallsInExpr(op.index.get());
            }
            if (expr->postfix.base &&
                expr->postfix.base->kind == Expr::Kind::Ident &&
                expr->postfix.base->ident &&
                !expr->postfix.base->ident->parts.empty() &&
                !expr->postfix.ops.empty() &&
                expr->postfix.ops[0].kind == Expr::PostfixOp::Kind::Call) {

                const std::string& callee = expr->postfix.base->ident->parts.back();
                auto it = decorated_to_wrapper_.find(callee);
                if (it != decorated_to_wrapper_.end()) {
                    std::vector<std::unique_ptr<Expr>> new_args;
                    new_args.push_back(makeAddrOfExpr(cloneExpr0(expr->postfix.base.get())));
                    for (auto& a : expr->postfix.ops[0].args) {
                        new_args.push_back(std::move(a));
                    }
                    auto rewritten = makeCallExpr(makeIdentExpr(it->second), std::move(new_args));
                    if (expr->postfix.ops.size() > 1) {
                        for (size_t i = 1; i < expr->postfix.ops.size(); ++i) {
                            rewritten->postfix.ops.push_back(std::move(expr->postfix.ops[i]));
                        }
                    }
                    *expr = std::move(*rewritten);
                    return;
                }
            }
            rewriteCallsInExpr(expr->postfix.base.get());
            break;
        }
        case Expr::Kind::Unary:
        case Expr::Kind::Move:
            rewriteCallsInExpr(expr->unary.expr.get());
            break;
        case Expr::Kind::Try:
            rewriteCallsInExpr(expr->try_expr.expr.get());
            break;
        case Expr::Kind::Group:
            rewriteCallsInExpr(expr->group.expr.get());
            break;
        case Expr::Kind::Cast:
            rewriteCallsInExpr(expr->cast.base.get());
            break;
        case Expr::Kind::Binary:
            rewriteCallsInExpr(expr->binary.lhs.get());
            rewriteCallsInExpr(expr->binary.rhs.get());
            break;
        case Expr::Kind::Assign:
            rewriteCallsInExpr(expr->assign.lhs.get());
            rewriteCallsInExpr(expr->assign.rhs.get());
            break;
        case Expr::Kind::Ternary:
            rewriteCallsInExpr(expr->ternary.cond.get());
            rewriteCallsInExpr(expr->ternary.then_expr.get());
            rewriteCallsInExpr(expr->ternary.else_expr.get());
            break;
        case Expr::Kind::StructInit:
            for (auto& f : expr->struct_init.fields) rewriteCallsInExpr(f.second.get());
            break;
        case Expr::Kind::ArrayLiteral:
            for (auto& item : expr->array_items) rewriteCallsInExpr(item.get());
            break;
        case Expr::Kind::Intrinsic:
            for (auto& a : expr->intrinsic.args) rewriteCallsInExpr(a.get());
            break;
        default:
            break;
    }
}

void DecoratorAndWrapperPhase::rewriteCallsInStmt(Stmt* stmt) {
    if (!stmt) return;
    switch (stmt->kind) {
        case Stmt::Kind::Block:
            for (auto& s : stmt->block.stmts) rewriteCallsInStmt(s.get());
            break;
        case Stmt::Kind::VarDecl:
            for (auto& it : stmt->var_decl.items) {
                rewriteCallsInExpr(it.init.get());
                for (auto& a : it.args) rewriteCallsInExpr(a.get());
            }
            break;
        case Stmt::Kind::Return:
            rewriteCallsInExpr(stmt->return_values.get());
            break;
        case Stmt::Kind::ExprStmt:
            rewriteCallsInExpr(stmt->expr_stmt.get());
            break;
        case Stmt::Kind::If:
            rewriteCallsInExpr(stmt->if_stmt.cond.get());
            rewriteCallsInStmt(stmt->if_stmt.then_block.get());
            for (auto& elif : stmt->if_stmt.elifs) {
                rewriteCallsInExpr(elif.cond.get());
                rewriteCallsInStmt(elif.block.get());
            }
            rewriteCallsInStmt(stmt->if_stmt.else_block.get());
            break;
        case Stmt::Kind::While:
            rewriteCallsInExpr(stmt->while_stmt.cond.get());
            rewriteCallsInStmt(stmt->while_stmt.body.get());
            break;
        case Stmt::Kind::DoStmt:
            rewriteCallsInStmt(stmt->do_stmt.body.get());
            rewriteCallsInExpr(stmt->do_stmt.cond.get());
            rewriteCallsInStmt(stmt->do_stmt.catch_body.get());
            break;
        case Stmt::Kind::SwitchCase:
            rewriteCallsInExpr(stmt->switch_stmt.expr.get());
            for (auto& c : stmt->switch_stmt.cases) {
                for (auto& v : c.values) rewriteCallsInExpr(v.get());
                rewriteCallsInStmt(c.body.get());
            }
            break;
        case Stmt::Kind::Unsafe:
            rewriteCallsInStmt(stmt->unsafe_stmt.stmt.get());
            break;
        case Stmt::Kind::ThrowStmt:
            rewriteCallsInExpr(stmt->throw_stmt.expr.get());
            break;
        case Stmt::Kind::Drop:
            rewriteCallsInExpr(stmt->drop_stmt.expr.get());
            break;
        case Stmt::Kind::Wipe:
            rewriteCallsInExpr(stmt->wipe_stmt.expr.get());
            break;
        case Stmt::Kind::ArrayStream:
            rewriteCallsInExpr(stmt->array_stream.target.get());
            for (auto& src : stmt->array_stream.sources) rewriteCallsInExpr(src.get());
            break;
        case Stmt::Kind::ForIn:
            rewriteCallsInExpr(stmt->for_in_stmt.iterable.get());
            rewriteCallsInExpr(stmt->for_in_stmt.where_cond.get());
            rewriteCallsInStmt(stmt->for_in_stmt.body.get());
            break;
        default:
            break;
    }
}

void DecoratorAndWrapperPhase::run(FileProgram* program) {
    if (!program) return;

    decorated_to_wrapper_.clear();
    collectWrappers(program);

    std::vector<std::unique_ptr<Node>> extra_top_decls;
    for (auto& node : program->decls) {
        if (auto fn = dynamic_cast<Function*>(node.get())) {
            if (fn->annotation) {
                std::vector<std::unique_ptr<Node>> dummy_members;
                transformFunction(fn, "", extra_top_decls, dummy_members);
            }
        } else if (auto st = dynamic_cast<StructDef*>(node.get())) {
            std::string st_name = (st->name && !st->name->parts.empty()) ? st->name->parts.back() : "";
            std::vector<std::unique_ptr<Node>> next_members;
            for (auto& mem : st->members) {
                if (auto mfn = dynamic_cast<Function*>(mem.get())) {
                    if (mfn->annotation) {
                        transformFunction(mfn, st_name, extra_top_decls, next_members);
                    }
                }
                next_members.push_back(std::move(mem));
            }
            st->members = std::move(next_members);
        }
    }

    for (auto& node : program->decls) {
        if (auto fn = dynamic_cast<Function*>(node.get())) {
            rewriteCallsInStmt(fn->body.get());
        } else if (auto st = dynamic_cast<StructDef*>(node.get())) {
            for (auto& mem : st->members) {
                if (auto mfn = dynamic_cast<Function*>(mem.get())) {
                    rewriteCallsInStmt(mfn->body.get());
                }
            }
        } else if (auto vd = dynamic_cast<VarDecl*>(node.get())) {
            for (auto& it : vd->items) {
                rewriteCallsInExpr(it.init.get());
                for (auto& a : it.args) rewriteCallsInExpr(a.get());
            }
        }
    }
}
