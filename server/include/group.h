#ifndef GROUP_H
#define GROUP_H

#include <sqlite3.h>

enum group_result {
    GROUP_OK,
    GROUP_INVALID_NAME,
    GROUP_INVALID_MESSAGE,
    GROUP_NOT_MEMBER,
    GROUP_NOT_OWNER,
    GROUP_ALREADY_MEMBER,
    GROUP_ALREADY_INVITED,
    GROUP_NO_INVITE,
    GROUP_USER_NOT_FOUND,
    GROUP_TRANSFER_REQUIRED,
    GROUP_ERROR
};

/**
 * @file group.h
 * @brief Các thao tác nhóm dùng user_id lấy từ phiên đã xác thực.
 * @note Mỗi hàm tự quản lý transaction trên db đã bật khóa ngoại.
 * Các chuỗi đầu vào là UTF-8 kết thúc bằng NUL. Chỉ đọc ID đầu ra khi
 * hàm trả GROUP_OK. GROUP_ERROR báo lỗi lưu dữ liệu.
 */

/**
 * @brief Tạo nhóm và thêm người tạo làm thành viên đầu tiên.
 * @param[in] name Tên nhóm dài 1 đến 80 ký tự sau khi bỏ dấu cách hai đầu.
 * @param[out] group_id ID nhóm sau khi lưu thành công.
 */
enum group_result group_create(sqlite3 *db, sqlite3_int64 user_id,
                               const char *name, sqlite3_int64 *group_id);

/**
 * @brief Thành viên gửi lời mời cho một tài khoản ngoài nhóm.
 * @param[in] invitee_id ID người nhận lời mời.
 */
enum group_result group_invite(sqlite3 *db, sqlite3_int64 user_id,
                               sqlite3_int64 group_id, sqlite3_int64 invitee_id);

/**
 * @brief Người nhận trả lời lời mời của chính mình.
 * @param[in] accept Khác 0 để tham gia, bằng 0 để từ chối.
 */
enum group_result group_reply_invite(sqlite3 *db, sqlite3_int64 user_id,
                                     sqlite3_int64 group_id, int accept);

/**
 * @brief Chủ nhóm xóa một thành viên khác và dọn tin nhóm chờ giao cho họ.
 * @param[in] member_id ID thành viên cần xóa.
 */
enum group_result group_remove_member(sqlite3 *db, sqlite3_int64 user_id,
                                      sqlite3_int64 group_id, sqlite3_int64 member_id);

/**
 * @brief Rời nhóm và chuyển quyền nếu người rời là chủ nhóm.
 * @param[in] successor_id ID thành viên kế nhiệm, dùng 0 cho thành viên thường.
 * @param[out] closed Bằng 1 nếu người cuối đã kết thúc nhóm.
 * @return GROUP_TRANSFER_REQUIRED nếu còn thành viên và người kế nhiệm không hợp lệ.
 */
enum group_result group_leave(sqlite3 *db, sqlite3_int64 user_id,
                              sqlite3_int64 group_id, sqlite3_int64 successor_id, int *closed);

/**
 * @brief Lưu tin và tạo mục chờ giao cho từng thành viên trừ người gửi.
 * @param[in] body Nội dung tối đa 4096 byte UTF-8.
 * @param[out] message_id ID dùng để chuyển phát và xác nhận tin.
 */
enum group_result group_send_message(sqlite3 *db, sqlite3_int64 user_id,
                                     sqlite3_int64 group_id, const char *body,
                                     sqlite3_int64 *message_id);

#endif
