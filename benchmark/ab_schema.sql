-- Only for the private MySQL instance created by ab_env.py.
CREATE DATABASE tinyweb CHARACTER SET utf8mb4 COLLATE utf8mb4_bin;
USE tinyweb;
CREATE TABLE user (
    user_id BIGINT UNSIGNED AUTO_INCREMENT PRIMARY KEY,
    username VARCHAR(128) NOT NULL UNIQUE,
    password VARCHAR(255) NOT NULL
) ENGINE=InnoDB;
CREATE TABLE object (
    object_id BIGINT UNSIGNED AUTO_INCREMENT PRIMARY KEY,
    content_hash CHAR(64) CHARACTER SET ascii NOT NULL UNIQUE,
    storage_path VARCHAR(128) NOT NULL,
    file_size BIGINT UNSIGNED NOT NULL,
    ref_count BIGINT UNSIGNED NOT NULL
) ENGINE=InnoDB;
CREATE TABLE file (
    file_id BIGINT UNSIGNED AUTO_INCREMENT PRIMARY KEY,
    user_id BIGINT UNSIGNED NOT NULL,
    file_name VARCHAR(255) NOT NULL,
    object_id BIGINT UNSIGNED NOT NULL,
    UNIQUE (user_id, file_name),
    INDEX (object_id)
) ENGINE=InnoDB;
CREATE TABLE share (
    share_id BIGINT UNSIGNED AUTO_INCREMENT PRIMARY KEY,
    file_id BIGINT UNSIGNED NOT NULL,
    share_token VARCHAR(128) NOT NULL UNIQUE,
    code_hash CHAR(64),
    expire_time DATETIME,
    created_at DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,
    INDEX (file_id)
) ENGINE=InnoDB;
