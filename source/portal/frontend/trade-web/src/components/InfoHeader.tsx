import { InfoCircleOutlined } from '@ant-design/icons';
import { Popover } from 'antd';
import type { IHeaderParams } from 'ag-grid-community';

export interface InfoHeaderParams extends IHeaderParams {
  description: string;
}

/** Clickable AG Grid header that explains the meaning of a column. */
export default function InfoHeader({ displayName, description }: InfoHeaderParams) {
  return (
    <Popover
      trigger="click"
      title={`${displayName}说明`}
      content={<span className="grid-header-info-content">{description}</span>}
    >
      <button
        type="button"
        className="grid-header-info"
        aria-label={`${displayName}说明`}
        onClick={(event) => event.stopPropagation()}
      >
        <span>{displayName}</span>
        <InfoCircleOutlined aria-hidden="true" />
      </button>
    </Popover>
  );
}
