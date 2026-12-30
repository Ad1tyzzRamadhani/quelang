std::unique_ptr<Stmt> ParseState::parseStmt() {

    const Token& tok = peek();

    // -------------------------
    // BLOCK
    // -------------------------
    if (tok.type == TokenType::LBRACE) {
        return parseBlock(); // sudah dipisah sesuai grammar
    }

    // -------------------------
    // IF
    // -------------------------
    if (match(TokenType::KW_IF)) {
        const Token& ifTok = tokens[pos - 1];
        auto stmt = std::make_unique<Stmt>();
        stmt->kind = Stmt::Kind::If;
        stmt->file = ifTok.file;
        stmt->line_start = ifTok.line;
        stmt->column_start = ifTok.column;


        consume(TokenType::LPAREN, "expected '(' after if keyword");

        stmt->if_stmt.cond = parseExpr();

        consume(TokenType::RPAREN, "expected ')' after if condition");

        stmt->if_stmt.then_block = parseStmt();

        // elif chain
        while (match(TokenType::KW_ELIF)) {
            consume(TokenType::LPAREN,"expected '(' after 'elif' keyword");
            auto cond = parseExpr();
            consume(TokenType::RPAREN,"expected ')' after 'elif' condition expression");
            Stmt::IfStmt::Elif e;
            e.cond = std::move(cond);
            e.block = parseStmt();

            stmt->if_stmt.elifs.push_back(std::move(e));
        }

        // else
        if (match(TokenType::KW_ELSE)) {
            stmt->if_stmt.else_block = parseStmt();
        }

        return stmt;
    }

    if (match(TokenType::KW_YIELD)) {
        const Token& yieldTok = tokens[pos - 1];
        auto stmt = std::make_unique<Stmt>();
        stmt->kind = Stmt::Kind::Yield;
        stmt->file = yieldTok.file;
        stmt->line_start = yieldTok.line;
        stmt->column_start = yieldTok.column;
        consume(TokenType::SEMICOLON, "expected ';' after yield statement");
        return stmt;
    }

    // -------------------------
    // FOR IN / WHERE LOOP
    // -------------------------
    if (match(TokenType::KW_FOR)) {
        const Token& forTok = tokens[pos - 1];
        auto stmt = std::make_unique<Stmt>();
        stmt->kind = Stmt::Kind::ForIn;
        stmt->file = forTok.file;
        stmt->line_start = forTok.line;
        stmt->column_start = forTok.column;

        consume(TokenType::LPAREN, "expected '(' after 'for' keyword");

        // Cek apakah ini deklarasi tipe baru atau identifier biasa via lookahead aman:
        // Pola 1 dengan tipe: [Type] [Ident] [KW_IN] -> contoh: int i in ...
        // Pola 2 tanpa tipe: [Ident] [KW_IN]         -> contoh: i in ...
        bool parsed_with_type = false;
        
        if (peek(0).type == TokenType::IDENT && peek(1).type == TokenType::KW_IN) {
            // Ini pasti pola 2 (tanpa tipe, misal: for (i in ...))
            parsed_with_type = false;
        } else if (peek(0).type == TokenType::IDENT && peek(1).type == TokenType::IDENT && peek(2).type == TokenType::KW_IN) {
            // Ini kemungkinan besar pola 1 dengan 1 kata tipe (misal: int i in ...)
            parsed_with_type = true;
        } else {
            // Gunakan lookahead umum: jika token setelah tipe adalah IDENT dan diikuti KW_IN
            size_t saved_pos = pos;
            try {
                parseType();
                if (peek().type == TokenType::IDENT && peek(1).type == TokenType::KW_IN) {
                    parsed_with_type = true;
                }
            } catch (...) {
                parsed_with_type = false;
            }
            pos = saved_pos; // Kembalikan posisi secara aman
        }

        if (parsed_with_type) {
            stmt->for_in_stmt.var_type = parseType();
            if (peek().type == TokenType::IDENT) {
                stmt->for_in_stmt.var_name = advance().value;
            } else {
                error("expected variable identifier after type in 'for' loop");
            }
        } else {
            stmt->for_in_stmt.var_type = nullptr;
            if (peek().type == TokenType::IDENT) {
                stmt->for_in_stmt.var_name = advance().value;
            } else {
                error("expected variable identifier in 'for' loop");
            }
        }

        consume(TokenType::KW_IN, "expected 'in' keyword after for-loop variable");

        // Parse ekspresi iterable (range(...) atau array)
        stmt->for_in_stmt.iterable = parseExpr();

        // Klausul opsional 'where'
        if (match(TokenType::KW_WHERE)) {
            stmt->for_in_stmt.where_cond = parseExpr();
        }

        consume(TokenType::RPAREN, "expected ')' after 'for' loop header");

        // Parse body loop
        stmt->for_in_stmt.body = parseStmt();

        return stmt;
    }

    // -------------------------
    // WHILE
    // -------------------------

    if (match(TokenType::KW_WHILE)) {
        const Token& whileTok = tokens[pos - 1];
        auto stmt = std::make_unique<Stmt>();
        stmt->kind = Stmt::Kind::While;
        stmt->file = whileTok.file;
        stmt->line_start = whileTok.line;
        stmt->column_start = whileTok.column;


        consume(TokenType::LPAREN, "expected '(' after 'while' keyword");
        stmt->while_stmt.cond = parseExpr();
        consume(TokenType::RPAREN, "expected ')' after 'while' condition expression");

        stmt->while_stmt.body = parseStmt();

        return stmt;
    }

    if (match(TokenType::KW_SWITCH))
        return parseSwitchStmt();
    // -------------------------
    // DO WHILE
    // -------------------------
    if (match(TokenType::KW_DO)) {
        const Token& doTok = tokens[pos - 1];
        auto stmt = std::make_unique<Stmt>();
        stmt->kind = Stmt::Kind::DoStmt;
        stmt->file = doTok.file;
        stmt->line_start = doTok.line;
        stmt->column_start = doTok.column;


        stmt->do_stmt.body = parseStmt();

        if (match(TokenType::KW_WHILE)) {
            consume(TokenType::LPAREN, "expected '(' after 'while' in do-while statement");
            stmt->do_stmt.cond = parseExpr();
            consume(TokenType::RPAREN,"expected ')' after 'while' condition in do-while statement");
            consume(TokenType::SEMICOLON,"expected ';' after do-while statement");

            return stmt;
        }
        if (match(TokenType::KW_CATCH)) {
            consume(TokenType::LPAREN,"expected '(' after 'catch' in do-catch statement");
            stmt->do_stmt.error_var = parseVarDecl();
            consume(TokenType::RPAREN,"expected ')' after error variable declaration in do-catch statement");
            stmt->do_stmt.catch_body = parseStmt();
            stmt->do_stmt.iscatch = true;

            return stmt;
        }
        error("expected 'while' or 'catch' keyword after 'do' statement body");
    }

    // -------------------------
    // RETURN
    // -------------------------
    if (match(TokenType::KW_RETURN)) {
        const Token& retTok = tokens[pos - 1];
        auto stmt = std::make_unique<Stmt>();
        stmt->kind = Stmt::Kind::Return;
        stmt->file = retTok.file;
        stmt->line_start = retTok.line;
        stmt->column_start = retTok.column;


        if (!check(TokenType::SEMICOLON))
            stmt->return_values = parseExpr();

        consume(TokenType::SEMICOLON,"expected ';' after return statement");

        return stmt;
    }

    // -------------------------
    // BREAK
    // -------------------------
    if (match(TokenType::KW_BREAK)) {
        const Token& breakTok = tokens[pos - 1];
        auto stmt = std::make_unique<Stmt>();
        stmt->kind = Stmt::Kind::Break;
        stmt->file = breakTok.file;
        stmt->line_start = breakTok.line;
        stmt->column_start = breakTok.column;

        consume(TokenType::SEMICOLON,"expected ';' after break statement");
        return stmt;
    }

    // -------------------------
    // CONTINUE
    // -------------------------
    if (match(TokenType::KW_CONTINUE)) {
        const Token& contTok = tokens[pos - 1];
        auto stmt = std::make_unique<Stmt>();
        stmt->kind = Stmt::Kind::Continue;
        stmt->file = contTok.file;
        stmt->line_start = contTok.line;
        stmt->column_start = contTok.column;

        consume(TokenType::SEMICOLON,"expected ';' after continue statement");
        return stmt;
    }

    if (match(TokenType::KW_UNSAFE)) {
        const Token& unsafeTok = tokens[pos - 1];
        auto stmt = std::make_unique<Stmt>();
        stmt->kind = Stmt::Kind::Unsafe;
        stmt->file = unsafeTok.file;
        stmt->line_start = unsafeTok.line;
        stmt->column_start = unsafeTok.column;

        stmt->unsafe_stmt.stmt = parseStmt();

        return stmt;
    }

    if (match(TokenType::KW_THROW)) {
        const Token& throwTok = tokens[pos - 1];
        auto stmt = std::make_unique<Stmt>();
        stmt->kind = Stmt::Kind::ThrowStmt;
        stmt->file = throwTok.file;
        stmt->line_start = throwTok.line;
        stmt->column_start = throwTok.column;

        stmt->throw_stmt.expr = parseExpr();
        consume(TokenType::SEMICOLON,"expected ';' after throw expression");

        return stmt;
    }

    // -------------------------
    // DROP / WIPE
    // -------------------------
    if (match(TokenType::KW_DROP)) {
        const Token& dropTok = tokens[pos - 1];
        auto stmt = std::make_unique<Stmt>();
        stmt->kind = Stmt::Kind::Drop;
        stmt->file = dropTok.file;
        stmt->line_start = dropTok.line;
        stmt->column_start = dropTok.column;
        if (match(TokenType::LBRACKET)) {
            stmt->drop_stmt.array_size = parseExpr();
            consume(TokenType::RBRACKET,"expected ']' after array size in drop statement");
        }
        stmt->drop_stmt.expr = parseExpr();
        consume(TokenType::SEMICOLON,"expected ';' after drop statement");

        return stmt;
    }

    if (match(TokenType::KW_WIPE)) {
        const Token& wipeTok = tokens[pos - 1];
        auto stmt = std::make_unique<Stmt>();
        stmt->kind = Stmt::Kind::Wipe;
        stmt->file = wipeTok.file;
        stmt->line_start = wipeTok.line;
        stmt->column_start = wipeTok.column;

        stmt->wipe_stmt.expr = parseExpr();
        consume(TokenType::SEMICOLON,"expected ';' after wipe statement");

        return stmt;
    }

    // -------------------------
    // LABEL
    // -------------------------
    if (tok.type == TokenType::IDENT && peek(1).type == TokenType::COLON) {
        const Token& labelTok = tok;
        auto stmt = std::make_unique<Stmt>();
        stmt->kind = Stmt::Kind::Label;
        stmt->file = labelTok.file;
        stmt->line_start = labelTok.line;
        stmt->column_start = labelTok.column;

        stmt->label = advance().value;
        consume(TokenType::COLON,"expected ':' after label identifier");

        return stmt;
    }

    // -------------------------
    // JUMPTO
    // -------------------------
    if (match(TokenType::KW_JUMPTO)) {
        const Token& jumpTok = tokens[pos - 1];
        auto stmt = std::make_unique<Stmt>();
        stmt->kind = Stmt::Kind::Jump;
        stmt->file = jumpTok.file;
        stmt->line_start = jumpTok.line;
        stmt->column_start = jumpTok.column;

        if (!check(TokenType::IDENT)) {
            error("expected target label identifier after 'jumpto'");
        }
        stmt->jump_target = advance().value;
        consume(TokenType::SEMICOLON,"expected ';' after jumpto target statement");

        return stmt;
    }

    // -------------------------
    // VARIABLE DECL / EXPRESSIONS
    // -------------------------
    if (isVarDeclAhead()) {
        const Token& varTok = peek();
        auto stmt = std::make_unique<Stmt>();
        stmt->kind = Stmt::Kind::VarDecl;
        stmt->file = varTok.file;
        stmt->line_start = varTok.line;
        stmt->column_start = varTok.column;

        stmt->var_decl = parseVarDecl();
        consume(TokenType::SEMICOLON,"expected ';' after variable declaration");

        return stmt;
    }

        // -------------------------
    // ARRAY STREAM STATEMENT
    // -------------------------
    // Kita cek apakah token depan bisa menjadi awal ekspresi, 
    // dan apakah setelah ekspresi tersebut terdapat token `<-` (TokenType::LEFT_ARROW).
    // Karena kita tidak punya fungsi lookahead kompleks, kita bisa memanfaatkan 
    // teknik parsing coba-coba (save position) atau mendeteksinya setelah parsing ekspresi pertama.
    {
        size_t saved_pos = pos;
        const Token& streamTok = peek();
        
        // Coba parse ekspresi pertama sebagai target
        auto targetExpr = parseExpr();
        
        if (match(TokenType::LEFT_ARROW)) {
            // Berhasil! Berarti ini adalah Array Stream Statement.
            auto stmt = std::make_unique<Stmt>();
            stmt->kind = Stmt::Kind::ArrayStream;
            stmt->file = streamTok.file;
            stmt->line_start = streamTok.line;
            stmt->column_start = streamTok.column;

            stmt->array_stream.target = std::move(targetExpr);

            // Ambil semua sumber di sisi kanan yang dipisahkan oleh `<-`
            do {
                stmt->array_stream.sources.push_back(parseExpr());
            } while (match(TokenType::LEFT_ARROW));

            consume(TokenType::SEMICOLON, "expected ';' after array stream statement");
            return stmt;
        } else {
            // Jika ternyata setelah ekspresi tidak ada `<-`, kembalikan posisi parser (rollback) 
            // agar bisa diproses normal sebagai ExprStmt atau assignment biasa.
            pos = saved_pos;
        }
    }


    // -------------------------
    // FALLBACK: ExprStmt
    // -------------------------
    {
        const Token& exprTok = peek();
        auto stmt = std::make_unique<Stmt>();
        stmt->kind = Stmt::Kind::ExprStmt;
        stmt->file = exprTok.file;
        stmt->line_start = exprTok.line;
        stmt->column_start = exprTok.column;

        stmt->expr_stmt = parseExpr();
        consume(TokenType::SEMICOLON,"expected ';' after expression statement");

        return stmt;
    }
}

VarDecl ParseState::parseVarDecl(Visibility visibility) {
    VarDecl decl;
    const Token& tok = peek();
    decl.file = tok.file;
    decl.line_start = tok.line;
    decl.column_start = tok.column;
    decl.visibility = visibility;

    // -------------------------
    // StorageOpt
    // -------------------------
    if (match(TokenType::KW_STATIC))
        decl.is_static = true;

    else if (match(TokenType::KW_EXTERN))
        decl.is_extern = true;

    else
        decl.is_none = true;

    // -------------------------
    // Type
    // -------------------------
    decl.type = parseType();

    // -------------------------
    // VarList
    // -------------------------
    do {

        VarDecl::Item item;

        if (peek().type != TokenType::IDENT)
            error("expected variable identifier name in declaration list");

        item.name = advance().value;

        if (match(TokenType::COLON)) {
            if (peek().type == TokenType::NUMBER)
            decl.type->bit_width = parseLiteral(advance());
            else error("expected numeric literal for bit width specification after colon");
        }
        if (match(TokenType::LBRACE)) {
            if (peek().type != TokenType::RBRACE) {
                item.args = parseArgList();
            }
            consume(TokenType::RBRACE,"expected '}' to close variable initialization arguments");
        }

        // -------------------------
        // VarInitOpt
        // -------------------------
        if (match(TokenType::EQ)) {
            item.init = parseExpr();
        }

        decl.items.push_back(std::move(item));

    } while (match(TokenType::COMMA));

    return decl;
}

std::unique_ptr<Stmt> ParseState::parseBlock() {
    const Token& braceTok = peek();
    consume(TokenType::LBRACE, "expected '{' to open code block");

    auto stmt = std::make_unique<Stmt>();
    stmt->file = braceTok.file;
    stmt->line_start = braceTok.line;
    stmt->column_start = braceTok.column;
    stmt->kind = Stmt::Kind::Block;

    while (!check(TokenType::RBRACE) &&
           !check(TokenType::EOF_TOKEN))
    {
        stmt->block.stmts.push_back(
            parseStmt()
        );
    }

    consume(TokenType::RBRACE, "expected '}' to close code block");

    return stmt;
}

std::unique_ptr<Stmt> ParseState::parseSwitchStmt() {
    const Token& tok = peek();
    auto stmt = std::make_unique<Stmt>();
    stmt->kind = Stmt::Kind::SwitchCase;
    stmt->file = tok.file;
    stmt->line_start = tok.line;
    stmt->column_start = tok.column;

    consume(TokenType::LPAREN,
        "expected '(' after 'switch' keyword");

    stmt->switch_stmt.expr = parseExpr();

    consume(TokenType::RPAREN,
        "expected ')' after 'switch' condition expression");

    consume(TokenType::LBRACE,
        "expected '{' to open switch body block");

    while (!check(TokenType::RBRACE) &&
           !check(TokenType::EOF_TOKEN))
    {
        Stmt::SwitchStmt::Case scase;

        // -------------------
        // case
        // -------------------
        if (match(TokenType::KW_CASE)) {

            scase.is_default = false;

            scase.values.push_back(parseExpr());

            consume(TokenType::COLON,
                "expected ':' after switch case value expression");

            scase.body = parseStmt();

            stmt->switch_stmt.cases.push_back(
                std::move(scase));

            continue;
        }

        // -------------------
        // default
        // -------------------
        if (match(TokenType::KW_DEFAULT)) {

            scase.is_default = true;

            consume(TokenType::COLON,
                "expected ':' after 'default' keyword");

            scase.body = parseStmt();

            stmt->switch_stmt.cases.push_back(
                std::move(scase));

            continue;
        }

        error("expected 'case' or 'default' keyword inside switch body");
    }

    consume(TokenType::RBRACE,
        "expected '}' to close switch body block");

    return stmt;
}
