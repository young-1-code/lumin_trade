-- 管理端初始化 root 账号。
-- 密码为 123456，首次登录后必须通过管理端修改；密码只保存 scrypt 哈希。
SET @admin_user_password_change_column_exists = (
  SELECT COUNT(*)
  FROM INFORMATION_SCHEMA.COLUMNS
  WHERE TABLE_SCHEMA = DATABASE()
    AND TABLE_NAME = 'admin_user'
    AND COLUMN_NAME = 'password_change_required'
);
SET @admin_user_password_change_sql = IF(
  @admin_user_password_change_column_exists = 0,
  'ALTER TABLE admin_user ADD COLUMN password_change_required TINYINT(1) NOT NULL DEFAULT 0',
  'SELECT 1'
);
PREPARE admin_user_password_change_stmt FROM @admin_user_password_change_sql;
EXECUTE admin_user_password_change_stmt;
DEALLOCATE PREPARE admin_user_password_change_stmt;

INSERT INTO admin_user (
  id, role, password_hash, totp, status, password_change_required, created_at
) VALUES (
  'root',
  'admin',
  'b6660bf3aa461942dc90ff5d29431b6f:14cb8cb8e897fca58ab0a6899dadc2c643b7af9cf67ebfabd0ec3a046a32bca4',
  '000000',
  'active',
  1,
  CURRENT_TIMESTAMP(6)
)
ON DUPLICATE KEY UPDATE
  password_change_required = IF(password_hash = VALUES(password_hash), 1, password_change_required);
